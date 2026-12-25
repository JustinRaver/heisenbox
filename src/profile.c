#include "profile.h"

#include "locks.h"
#include "shared.h"
#include "syscalls.h"

#define VISITS 12
#define TARGETS 16

// The last few that touched a piece of memory.
typedef struct {
  struct visit {
    uint32_t thread, point;
    uint32_t locks;        // number of the set that the thread held
    uint32_t threads;      // how many existed
    bool writes;
  } visit[VISITS];
  uint32_t count;
} visits_t;

typedef struct {
  observer_t observer;
  shared_t shared;
  locks_t locks;
  bool second;
  map_t visited;           // memory to its number in the list, plus one
  visits_t *visits;
  uint32_t visits_count, visits_cap;
  map_t point_index, pair_index;
  struct {
    uint64_t pc, back;     // where it was when it was met first, and where that function returned to
    uint32_t thread, age;  // who met it and when, which gives it a name
    bool open;             // part of an open pair, or a system call
    bool unguarded;        // the same, but one of the two threads may have ended before the other came
  } met[MOST_FOUND_POINTS];
  struct {
    int depth;
    uint32_t count;
    uint64_t target[TARGETS];
  } outer[MAX_THREADS];    // the functions that each thread called from its outermost one
  struct {
    uint32_t point;
    bool moves_data;       // the kernel uses memory of the program for it, or may do so
  } call[MAX_THREADS];     // the system call in which each thread is
  profile_t *result;
} watch_t;

static uint32_t add_point(watch_t *w, machine_t *m, uint32_t thread, uint64_t pc) {
  profile_t *r = w->result;
  uint64_t page = m->cpu.page->identity;
  uint32_t slot = (uint32_t)(pc & (PAGE_SIZE - 1)) >> 1;
  if (r->point_count == MOST_FOUND_POINTS) return NO_POINT;
  uint32_t *at = map_put(&w->point_index, mix(page, slot));
  if (!*at) {
    r->points[r->point_count].page = page;
    r->points[r->point_count].slot = slot;
    r->points[r->point_count].hits = 0;
    w->met[r->point_count].pc = pc;
    w->met[r->point_count].back = m->cpu.x[1];
    w->met[r->point_count].thread = thread;
    w->met[r->point_count].age = m->mapping_count;
    *at = ++r->point_count;
  }
  r->points[*at - 1].hits++;
  return *at - 1;
}

static void add_pair(watch_t *w, const thread_t *threads, const struct visit *first, const struct visit *second) {
  profile_t *r = w->result;
  if (second->thread >= first->threads) return;  // it did not exist yet
  uint32_t *known = map_put(&w->pair_index, (uint64_t)first->point << 32 | second->point);
  if (!*known) {
    if (r->pair_count == MOST_FOUND_PAIRS) return;
    r->pairs[r->pair_count].first = first->point;
    r->pairs[r->pair_count].second = second->point;
    r->pairs[r->pair_count].open = false;
    *known = ++r->pair_count;
  }
  if (r->pairs[*known - 1].open) return;
  r->pairs[*known - 1].first_by = threads[first->thread].name;
  r->pairs[*known - 1].second_by = threads[second->thread].name;
  if (locks_overlap(&w->locks, first->locks, second->locks)) return;
  w->met[first->point].unguarded = w->met[second->point].unguarded = true;
  if (threads[first->thread].ended) return;
  r->pairs[*known - 1].open = w->met[first->point].open = w->met[second->point].open = true;
}

static void add_visit(watch_t *w, const thread_t *threads, uint32_t granule, struct visit now) {
  uint32_t *at = map_put(&w->visited, (uint64_t)granule + 1);
  if (!*at) {
    if (w->visits_count == w->visits_cap) {
      w->visits_cap = w->visits_cap ? w->visits_cap * 2 : 1024;
      w->visits = realloc(w->visits, w->visits_cap * sizeof *w->visits);
      if (!w->visits) abort();
    }
    w->visits[w->visits_count++].count = 0;
    *at = w->visits_count;
  }
  visits_t *v = &w->visits[*at - 1];
  bool known = false;
  for (uint32_t i = 0; i < v->count && i < VISITS; i++) {
    const struct visit *other = &v->visit[i];
    if (other->thread == now.thread) known |= other->point == now.point && other->locks == now.locks;
    else if (other->writes || now.writes) add_pair(w, threads, other, &now);
  }
  if (!known) v->visit[v->count++ % VISITS] = now;
}

static void meet(watch_t *w, machine_t *m, uint32_t granule, uint32_t thread, uint32_t point, bool writes) {
  struct visit now = {thread, point, locks_of(&w->locks, thread), m->schedule.thread_count, writes};
  if (point != NO_POINT) add_visit(w, m->schedule.threads, granule, now);
}

static void watch_access(observer_t *o, machine_t *m, const access_t *a) {
  watch_t *w = (watch_t *)o;
  uint32_t thread = shared_thread(&w->shared, m);
  if (thread == NOBODY || (a->by_kernel && !w->call[thread].moves_data)) return;
  uint32_t granule = shared_granule(&w->shared, m, a->va);
  if (granule == NOBODY) return;
  bool writes = a->kind == ACCESS_WRITE || a->kind == ACCESS_ATOMIC;
  if (!w->second) shared_mark(&w->shared, granule, thread, writes);
  else if (shared_conflicts(&w->shared, granule)) meet(w, m, granule, thread, a->by_kernel ? w->call[thread].point : add_point(w, m, thread, a->pc), writes);
  if (writes && !a->by_kernel) locks_change(&w->locks, thread, (uint64_t)granule << 3 | (a->va & 7), a);
}

// A thread takes away memory that others may still want to use.
typedef struct {
  watch_t *w;
  machine_t *m;
  uint32_t thread;
} taking_t;

static void take_away(void *context, uint32_t granule) {
  taking_t *t = context;
  watch_t *w = t->w;
  if (w->second && shared_conflicts(&w->shared, granule)) meet(w, t->m, granule, t->thread, w->call[t->thread].point, true);
  if (!w->second && shared_with_others(&w->shared, t->m, granule, t->thread)) shared_mark(&w->shared, granule, t->thread, true);
}

static void watch_syscall(observer_t *o, machine_t *m, uint64_t pc) {
  watch_t *w = (watch_t *)o;
  uint32_t thread = shared_thread(&w->shared, m);
  uint64_t number = m->cpu.x[17], from, to;
  if (thread == NOBODY) return;
  uint32_t point = w->second ? add_point(w, m, thread, pc) : NO_POINT;
  if (point != NO_POINT) w->met[point].open = w->met[point].unguarded = true;
  w->call[thread].point = point;
  w->call[thread].moves_data = syscall_moves_data(number);
  if (syscall_takes_memory(number, &m->cpu.x[10], &from, &to)) shared_range(&w->shared, m, from, to, take_away, &(taking_t){w, m, thread});
}

static void watch_resumed(observer_t *o, machine_t *m) {
  watch_t *w = (watch_t *)o;
  uint32_t thread = shared_thread(&w->shared, m);
  if (thread != NOBODY) w->call[thread].moves_data = false;
  shared_forget(&w->shared);
}

static void watch_event(observer_t *o, machine_t *m, const uint64_t *arg) { shared_event(&((watch_t *)o)->shared, m, arg); }

static void watch_call(observer_t *o, machine_t *m, uint64_t target, uint64_t back) {
  watch_t *w = (watch_t *)o;
  uint32_t thread = w->second ? shared_thread(&w->shared, m) : NOBODY, i = 0;
  if (thread == NOBODY || back == target) return;
  w->outer[thread].depth += back ? 1 : -1;
  if (!back || w->outer[thread].depth != 2) return;
  while (i < w->outer[thread].count && w->outer[thread].target[i] != target) i++;
  if (i < TARGETS && i == w->outer[thread].count) w->outer[thread].target[w->outer[thread].count++] = target;
}

// The C library calls the start function of a thread from there, among a few of its own.
static uint32_t kind_of_thread(const watch_t *w, uint32_t thread) {
  uint64_t sum = 0;
  for (uint32_t i = 0; i < w->outer[thread].count; i++) sum += mix(1, w->outer[thread].target[i]);
  return (uint32_t)mix(2, sum);
}

static void watch_choice(observer_t *o, machine_t *m, const choice_t *choice) {
  (void)m, (void)choice;
  shared_forget(&((watch_t *)o)->shared);
}

// It takes long to look up what a place in the code is called, so that is done only once.
static void rank_points(const watch_t *w, const box_t *b, files_t *files) {
  profile_t *r = w->result;
  names_t names = names_of(b->m, files);
  for (uint32_t i = 0; i < r->point_count; i++) {
    const point_t *known = points_find(&b->points, r->points[i].page, r->points[i].slot);
    uint32_t thread = w->met[i].thread, age = w->met[i].age;
    r->points[i].own = known ? known->own
                             : source_of(&names, thread, age, w->met[i].pc) == OWN_SOURCE ||
                                   source_of(&names, thread, age, w->met[i].back - 1) == OWN_SOURCE;
    r->points[i].rank = r->points[i].own && w->met[i].unguarded ? OWN_POINT : w->met[i].open ? OPEN_POINT : OTHER_POINT;
  }
  names_free(&names);
}

void profile_run(box_t *b, const plan_t *plan, files_t *files, profile_t *result) {
  machine_t *m = b->m;
  coverage_t *coverage = m->schedule.coverage;
  static watch_t w;
  memset(&w, 0, sizeof w);
  w.observer = (observer_t){.access = watch_access, .syscall = watch_syscall, .resumed = watch_resumed,
                            .call = watch_call, .choice = watch_choice, .event = watch_event};
  w.result = result;
  result->point_count = result->pair_count = result->thread_count = 0;
  shared_init(&w.shared, m);
  locks_init(&w.locks);
  m->schedule.coverage = NULL;
  cpu_flush_code(&m->cpu);
  m->observer = &w.observer;
  for (int pass = 0; pass < 2; pass++) {
    w.second = pass == 1;
    shared_begin(&w.shared, w.second);
    for (uint32_t i = 0; i < w.locks.word_count; i++)
      if (!shared_conflicts(&w.shared, (uint32_t)(w.locks.words[i].place >> 3))) w.locks.words[i].no_lock = true;
    locks_begin(&w.locks);
    memset(w.call, 0, sizeof w.call);
    box_run(b, plan);
  }
  m->observer = NULL;
  rank_points(&w, b, files);
  for (uint32_t i = 0; i < m->schedule.thread_count; i++) {
    if (!w.outer[i].count) continue;
    result->threads[result->thread_count].name = m->schedule.threads[i].name;
    result->threads[result->thread_count++].kind = kind_of_thread(&w, i);
  }
  cpu_flush_code(&m->cpu);
  m->schedule.coverage = coverage;
  shared_free(&w.shared);
  locks_free(&w.locks);
  free(w.visited.entries), free(w.visits), free(w.point_index.entries), free(w.pair_index.entries);
}
