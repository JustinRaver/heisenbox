#include "schedule.h"

#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "machine.h"

enum { EVENT_FORK, EVENT_EXEC, EVENT_EXIT, EVENT_MMAP, EVENT_WAKE, EVENT_YIELD };

// A thread that keeps the processor for so many clock ticks (of 1 ms) while others want it is
// probably waiting for one of them in a loop.
#define SPINNING 3

static uint64_t next_random(uint64_t *state) {
  uint64_t z = *state += 0x9e3779b97f4a7c15ull;
  return mix(0, z);
}

// ---- points ----

static uint64_t point_key(uint64_t page, uint32_t slot) { return mix(page, slot); }

uint32_t points_add(points_t *p, uint64_t page, uint32_t slot) {
  uint32_t *at = map_put(&p->index, point_key(page, slot));
  if (*at) return *at - 1;
  if (p->count == p->cap) {
    p->cap = p->cap ? p->cap * 2 : 256;
    p->list = realloc(p->list, p->cap * sizeof *p->list);
    if (!p->list) abort();
  }
  p->list[p->count] = (point_t){.page = page, .slot = slot};
  *at = ++p->count;
  return p->count - 1;
}

uint32_t machine_find_point(cpu_t *c, const code_page_t *page, uint32_t slot) {
  const points_t *p = c->m->schedule.points;
  if (!p) return NO_POINT;
  uint32_t *at = map_get(&p->index, point_key(page->identity, slot));
  return at ? *at - 1 : NO_POINT;
}

// ---- what to follow ----

void schedule_init(schedule_t *s) {
  s->threads = calloc(MAX_THREADS, sizeof *s->threads);
  if (!s->threads) abort();
  s->last = NOBODY;
}

// Forgets all counts. To be called while no run is under way; decoded code has to be flushed.
void schedule_use_points(schedule_t *s, const points_t *points) {
  size_t size = s->points ? (size_t)MAX_THREADS * s->points->count * sizeof *s->hits : 0;
  if (size) munmap(s->hits, size);
  free(s->totals);
  free(s->armed);
  s->points = points;
  s->hits = NULL;
  s->totals = calloc(points->count + 1, sizeof *s->totals);
  s->armed = calloc(points->count + 1, sizeof *s->armed);
  if (!s->totals || !s->armed) abort();
  if (!points->count) return;
  s->hits = mmap(NULL, (size_t)MAX_THREADS * points->count * sizeof *s->hits, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANON, -1, 0);
  if (s->hits == MAP_FAILED) abort();
}

static void begin(schedule_t *s, enum mode mode) {
  s->mode = mode;
  s->log_count = s->choices = s->switches = s->endings = 0;
  s->path = 0;
  if (s->points) memset(s->armed, 0, s->points->count * sizeof *s->armed);
}

static int64_t random_priority(const schedule_t *s, const thread_t *t) {
  return (int64_t)(mix(s->plan.seed, t->name) >> 2) + 1;
}

void schedule_follow_default(schedule_t *s) { begin(s, FOLLOW_DEFAULT); }

void schedule_follow_plan(schedule_t *s, const plan_t *plan) {
  begin(s, FOLLOW_PLAN);
  s->plan = *plan;
  s->random = plan->seed;
  s->lowest = 0;
  for (uint32_t i = 0; i < s->thread_count; i++) s->threads[i].priority = random_priority(s, &s->threads[i]);
  for (uint32_t i = 0; i < plan->alarms; i++) s->armed[plan->alarm[i].point] = true;
}

static uint64_t departure_key(uint32_t thread, uint32_t why, uint32_t point, uint32_t count) {
  return mix(mix(thread, (uint64_t)why << 32 | point), count);
}

void schedule_follow_list(schedule_t *s, const departure_t *list, uint32_t count) {
  begin(s, FOLLOW_LIST);
  s->list = list;
  s->list_count = count;
  map_clear(&s->list_index);
  for (uint32_t i = 0; i < count; i++) {
    const departure_t *d = &list[i];
    *map_put(&s->list_index, departure_key(d->thread, d->why, d->point, d->count)) = i + 1;
    if (d->why == WHY_POINT && d->point < s->points->count) s->armed[d->point] = true;
  }
}

static const departure_t *find_departure(const schedule_t *s, uint32_t thread, uint32_t why, uint32_t point, uint32_t count) {
  uint32_t *at = map_get(&s->list_index, departure_key(thread, why, point, count));
  return at ? &s->list[*at - 1] : NULL;
}

// ---- threads ----

thread_t *schedule_find(schedule_t *s, uint64_t task) {
  uint32_t *at = map_get(&s->by_task, task);
  return at && *at ? &s->threads[*at - 1] : NULL;
}

static void thread_created(schedule_t *s, uint64_t task, int32_t pid, int32_t process, uint64_t parent_task, uint64_t comm) {
  if (s->thread_count == MAX_THREADS) return;
  thread_t *parent = schedule_find(s, parent_task);
  thread_t *t = &s->threads[s->thread_count++];
  *t = (thread_t){.task = task, .comm = comm, .pid = pid, .process = process, .system = pid == 1};
  t->parent = parent ? (uint32_t)(parent - s->threads) : NOBODY;
  t->name = (uint32_t)mix(parent ? parent->name : 0, parent ? ++parent->children : 0);
  if (s->mode == FOLLOW_PLAN) t->priority = random_priority(s, t);
  *map_put(&s->by_task, task) = s->thread_count;
}

// The agent is about to run the test. From here on the box decides.
void schedule_start(schedule_t *s) {
  s->started = true;
  for (uint32_t i = 0; i < s->thread_count; i++)
    if (s->threads[i].system) s->last = i;
}

void schedule_restore(schedule_t *s, const thread_t *threads, uint32_t count, uint32_t last, bool started) {
  if (s->hits) memset(s->hits, 0, (size_t)s->thread_count * s->points->count * sizeof *s->hits);
  if (s->totals) memset(s->totals, 0, s->points->count * sizeof *s->totals);
  memcpy(s->threads, threads, count * sizeof *threads);
  s->thread_count = count;
  s->last = last;
  s->started = started;
  map_clear(&s->by_task);
  for (uint32_t i = 0; i < count; i++) *map_put(&s->by_task, threads[i].task) = i + 1;
  s->interrupted = s->yielded = s->woke = false;
  s->delay = 0;
}

void schedule_event(machine_t *m, const uint64_t *arg) {
  schedule_t *s = &m->schedule;
  thread_t *t = schedule_find(s, arg[1]);
  switch (arg[0]) {
    case EVENT_FORK:
      thread_created(s, arg[1], (int32_t)arg[2], (int32_t)arg[3], arg[4], arg[5]);
      break;
    case EVENT_EXIT:
      if (t) t->ended = ++s->endings, t->end_code = (int64_t)arg[2], t->end_pc = arg[3];
      break;
    case EVENT_WAKE:
      if (t && !t->system) s->woke = true;
      break;
    case EVENT_YIELD: s->yielded = true; break;
    case EVENT_EXEC: machine_program_started(m, t); break;
    case EVENT_MMAP: machine_program_mapped(m, t, arg[2], arg[3], arg[4], arg[5]); break;
  }
}

// ---- choosing ----

// The runnable thread that comes after `last` in order of creation.
static uint32_t next_in_order(const uint32_t *runnable, uint32_t n, uint32_t last) {
  uint32_t first = NOBODY, after = NOBODY;
  for (uint32_t i = 0; i < n; i++) {
    if (runnable[i] < first) first = runnable[i];
    if (runnable[i] > last && runnable[i] < after) after = runnable[i];
  }
  return last != NOBODY && after != NOBODY ? after : first;
}

static uint32_t follow_plan(schedule_t *s, const uint32_t *runnable, uint32_t n, enum why why, bool gives_way, uint32_t dull) {
  if (s->plan.rule == RULE_ORDER) return why == WHY_POINT ? next_in_order(runnable, n, s->last) : dull;
  if (s->plan.rule == RULE_WALK) {
    if (!gives_way && why != WHY_BLOCK && next_random(&s->random) % 4) return s->last;
    uint32_t others = 0, other[n];
    for (uint32_t i = 0; i < n; i++)
      if (runnable[i] != s->last) other[others++] = runnable[i];
    return others ? other[next_random(&s->random) % others] : s->last;
  }
  if (gives_way) s->threads[s->last].priority = --s->lowest;
  uint32_t best = runnable[0];
  for (uint32_t i = 1; i < n; i++)
    if (s->threads[runnable[i]].priority > s->threads[best].priority) best = runnable[i];
  return best;
}

static void log_departure(schedule_t *s, departure_t d) {
  if (s->log_count == s->log_cap) {
    s->log_cap = s->log_cap ? s->log_cap * 2 : 256;
    s->log = realloc(s->log, s->log_cap * sizeof *s->log);
    if (!s->log) abort();
  }
  s->log[s->log_count++] = d;
}

static uint32_t choose(machine_t *m, const uint32_t *runnable, uint32_t n, choice_t *made) {
  schedule_t *s = &m->schedule;
  thread_t *last = &s->threads[s->last];
  bool can_go_on = false;
  for (uint32_t i = 0; i < n; i++) can_go_on |= runnable[i] == s->last;

  enum why why = !can_go_on ? WHY_BLOCK : s->interrupted ? WHY_POINT : s->yielded ? WHY_YIELD : s->woke ? WHY_WAKE : WHY_TICK;
  *made = (choice_t){.why = why, .from = s->last, .dull = runnable[0]};
  if (why == WHY_TICK) last->ticks++;
  if (n == 1) {
    // Nothing to choose. A delay still has to be written down.
    if (s->record && s->interrupted && s->delay)
      log_departure(s, (departure_t){last->name, last->name, WHY_POINT, s->point, s->hits[(size_t)s->last * s->points->count + s->point], s->delay});
    return runnable[0];
  }

  s->choices++;
  bool gives_way = why == WHY_POINT || why == WHY_YIELD || (why == WHY_TICK && last->ticks >= SPINNING);
  uint32_t dull = can_go_on && (!gives_way || why == WHY_POINT) ? s->last : next_in_order(runnable, n, s->last);

  uint32_t count = why == WHY_POINT ? s->hits[(size_t)s->last * s->points->count + s->point] : ++last->met[why];
  uint32_t point = why == WHY_POINT ? s->point : 0, choice = dull;
  if (s->mode == FOLLOW_PLAN) {
    choice = follow_plan(s, runnable, n, why, gives_way, dull);
  } else if (s->mode == FOLLOW_LIST) {
    const departure_t *d = find_departure(s, last->name, why, point, count);
    for (uint32_t i = 0; d && i < n; i++)
      if (s->threads[runnable[i]].name == d->next) choice = runnable[i];
  }
  if (s->record && (choice != dull || (why == WHY_POINT && s->delay)))
    log_departure(s, (departure_t){last->name, s->threads[choice].name, why, point, count, why == WHY_POINT ? s->delay : 0});
  made->dull = dull;
  return choice;
}

int64_t schedule_choose(machine_t *m, uint64_t pa, uint64_t count) {
  schedule_t *s = &m->schedule;
  uint32_t runnable[count];
  uint64_t tasks[count];
  if (!s->started || s->last == NOBODY || !count || !cpu_read_physical(&m->cpu, pa, tasks, count * 8)) return -1;
  for (uint64_t i = 0; i < count; i++) {
    const thread_t *t = schedule_find(s, tasks[i]);
    if (!t || t->system) return (int64_t)i;
    runnable[i] = (uint32_t)(t - s->threads);
  }
  choice_t made;
  uint32_t chosen = choose(m, runnable, (uint32_t)count, &made);
  made.to = chosen;
  s->path = mix(s->path, s->threads[chosen].name);
  if (chosen != s->last) {
    s->switches++;
    s->threads[chosen].ticks = 0;
  }
  if (m->observer && m->observer->choice) m->observer->choice(m->observer, m, &made);
  s->last = chosen;
  s->interrupted = s->yielded = s->woke = false;
  s->delay = 0;
  for (uint64_t i = 0; i < count; i++)
    if (runnable[i] == chosen) return (int64_t)i;
  return -1;
}

// ---- points, met by the processor ----

bool machine_point(cpu_t *c, uint32_t point, uint64_t pc) {
  schedule_t *s = &c->m->schedule;
  thread_t *t = schedule_find(s, c->sscratch);
  if (!s->started || !t || t->system) return false;
  if (t->resume_at == pc) {
    t->resume_at = 0;
    return false;
  }
  uint32_t hit = ++s->hits[(size_t)(t - s->threads) * s->points->count + point];
  uint64_t total = ++s->totals[point], delay = 0;
  bool stop = false;
  if (s->mode == FOLLOW_LIST && s->armed[point]) {
    const departure_t *d = find_departure(s, t->name, WHY_POINT, point, hit);
    stop = d != NULL;
    delay = d ? d->delay : 0;
  } else if (s->mode == FOLLOW_PLAN) {
    for (uint32_t i = 0; s->armed[point] && i < s->plan.alarms; i++) {
      if (s->plan.alarm[i].point != point || s->plan.alarm[i].hit != total) continue;
      stop = true;
      delay = s->plan.alarm[i].delay;
    }
    if (s->plan.rule == RULE_WALK && next_random(&s->random) % s->plan.walk == 0) stop = true;
  }
  if (!stop) return false;
  t->resume_at = pc;
  s->interrupted = true;
  s->point = point;
  s->delay = delay;
  return true;
}
