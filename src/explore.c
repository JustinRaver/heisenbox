#include "explore.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include "shared.h"

static void *shared_memory(size_t size) {
  void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
  if (p == MAP_FAILED) abort();
  return p;
}

// ---- one run ----

void box_init(box_t *b, machine_t *m, int workers) {
  *b = (box_t){.m = m, .workers = workers, .instruction_limit = 2000000000, .time_limit = 60000000000};
  b->start = machine_snapshot(m);
  schedule_use_points(&m->schedule, &b->points);
}

outcome_t box_run(box_t *b) {
  machine_t *m = b->m;
  uint64_t begin = m->cpu.icount;
  m->deadline = machine_time(m) + b->time_limit;
  enum stop_reason reason = machine_run(m, begin + b->instruction_limit);
  return (outcome_t){reason, reason == STOP_EXIT ? m->exit_code : 0, m->cpu.icount - begin, m->schedule.path};
}

bool outcome_fails(const outcome_t *o) { return o->reason != STOP_EXIT || o->exit_code != 0; }

bool outcome_same(const outcome_t *a, const outcome_t *b) {
  // Whether a program hangs asleep or busy often depends on details nobody cares about.
  bool a_hangs = a->reason != STOP_EXIT, b_hangs = b->reason != STOP_EXIT;
  return a_hangs == b_hangs && a->exit_code == b->exit_code;
}

// ---- many runs at once ----

typedef void prepare_t(box_t *b, const void *context, uint64_t job);
typedef bool accept_t(const void *context, const outcome_t *o);

// Runs the jobs 0 to count-1 on all workers. Returns the lowest number whose outcome is
// accepted, or count. Jobs above that number may not have run: their reason is STOP_NONE.
static uint64_t run_jobs(box_t *b, uint64_t count, prepare_t *prepare, accept_t *accept, const void *context, outcome_t *outcomes) {
  struct {
    _Atomic uint64_t next, best;
  } *shared = shared_memory(sizeof *shared);
  atomic_store(&shared->best, count);
  uint64_t workers = count < (uint64_t)b->workers ? count : (uint64_t)b->workers;
  pid_t pids[256];
  fflush(NULL);
  for (uint64_t w = 0; w < workers; w++) {
    pids[w] = fork();
    if (pids[w] < 0) {
      perror("heisenbox: fork");
      exit(3);
    }
    if (pids[w]) continue;
    for (;;) {
      uint64_t job = atomic_fetch_add(&shared->next, 1);
      if (job >= atomic_load(&shared->best)) _exit(0);
      machine_restore(b->m, b->start);
      prepare(b, context, job);
      outcomes[job] = box_run(b);
      if (!accept(context, &outcomes[job])) continue;
      uint64_t best = atomic_load(&shared->best);
      while (job < best && !atomic_compare_exchange_weak(&shared->best, &best, job)) {}
    }
  }
  bool broken = false;
  for (uint64_t w = 0; w < workers; w++) {
    int status;
    if (waitpid(pids[w], &status, 0) < 0 || status) broken = true;
  }
  if (broken) {
    fprintf(stderr, "heisenbox: a worker process has died; this is a bug in heisenbox\n");
    exit(3);
  }
  uint64_t best = atomic_load(&shared->best);
  munmap(shared, sizeof *shared);
  for (uint64_t i = 0; i < count; i++) {
    if (outcomes[i].reason == STOP_NONE) continue;
    b->runs++;
    b->instructions += outcomes[i].instructions;
    uint32_t *seen = map_put(&b->seen, outcomes[i].path);
    if (!(*seen)++) b->paths++;
  }
  return best;
}

#define MOST_SINGLES 5000

// ---- profile ----
// Two identical traced runs: the first finds memory that several threads touch and at least
// one of them changes, the second finds the instructions that do so.

typedef struct {
  observer_t observer;
  shared_t shared;
  bool second;
  points_t *points;
} profile_t;

static void add_point(profile_t *p, machine_t *m, uint64_t pc) {
  points_add(p->points, m->cpu.page->identity, (uint32_t)(pc & (PAGE_SIZE - 1)) >> 1);
}

static void profile_access(observer_t *o, machine_t *m, const access_t *a) {
  profile_t *p = (profile_t *)o;
  uint32_t thread = shared_thread(&p->shared, m);
  uint32_t granule = thread == NOBODY ? NOBODY : shared_granule(&p->shared, m, a->va);
  if (granule == NOBODY) return;
  if (!p->second) shared_mark(&p->shared, granule, thread, a->kind == ACCESS_WRITE || a->kind == ACCESS_ATOMIC);
  else if (shared_conflicts(&p->shared, granule)) add_point(p, m, a->pc);
}

static void profile_syscall(observer_t *o, machine_t *m, uint64_t pc) {
  profile_t *p = (profile_t *)o;
  if (p->second && shared_thread(&p->shared, m) != NOBODY) add_point(p, m, pc);
  shared_forget(&p->shared);
}

static void profile_choice(observer_t *o, machine_t *m, const choice_t *choice) {
  (void)m, (void)choice;
  shared_forget(&((profile_t *)o)->shared);
}

static void profile_round(box_t *b, const plan_t *plan) {
  static const points_t none = {0};
  machine_t *m = b->m;
  profile_t p = {.observer = {.access = profile_access, .syscall = profile_syscall, .choice = profile_choice},
                 .points = &b->points};
  shared_init(&p.shared, m);
  schedule_use_points(&m->schedule, &none);
  for (int pass = 0; pass < 2; pass++) {
    p.second = pass == 1;
    shared_forget(&p.shared);
    machine_restore(m, b->start);
    cpu_flush_code(&m->cpu);
    if (plan) schedule_follow_plan(&m->schedule, plan);
    else schedule_follow_default(&m->schedule);
    m->observer = &p.observer;
    box_run(b);
    m->observer = NULL;
  }
  shared_free(&p.shared);
}

// All places for one forced switch: the first time each point is met, then the second time
// each is met, and so on, so that no loop can crowd out the rest.
static void list_singles(box_t *b) {
  uint64_t most = 0, total = 0;
  for (uint32_t i = 0; i < b->points.count; i++) {
    total += b->points.list[i].hits;
    if (b->points.list[i].hits > most) most = b->points.list[i].hits;
  }
  if (total > MOST_SINGLES) total = MOST_SINGLES;
  b->singles = malloc(total * sizeof *b->singles + 1);
  if (!b->singles) abort();
  for (uint64_t hit = 1; hit <= most && b->single_count < total; hit++)
    for (uint32_t i = 0; i < b->points.count && b->single_count < total; i++)
      if (b->points.list[i].hits >= hit) b->singles[b->single_count++] = (struct single){i, hit};
}

void explore_profile(box_t *b, uint32_t rounds, uint64_t seed) {
  machine_t *m = b->m;
  profile_round(b, NULL);
  for (uint32_t i = 1; i < rounds; i++)
    profile_round(b, &(plan_t){.rule = RULE_PRIORITY, .seed = mix(seed, i)});

  // One plain run counts how often each of them is met.
  schedule_use_points(&m->schedule, &b->points);
  machine_restore(m, b->start);
  cpu_flush_code(&m->cpu);
  schedule_follow_default(&m->schedule);
  box_run(b);
  for (uint32_t i = 0; i < b->points.count; i++) b->points.list[i].hits = m->schedule.totals[i];
  list_singles(b);
}

// ---- search ----

typedef struct {
  uint64_t seed, first;
  uint64_t total_hits;
} search_t;

static uint64_t draw(uint64_t *state, uint64_t below) { return mix(0x5851f42d4c957f2dull, ++*state) % below; }

// Many races need only two or three switches at the right places. So a random schedule gives
// every thread a priority, always runs the highest one, and stops the running thread at a few
// points, where it falls behind all others. (This is the idea of "A Randomized Scheduler with
// Probabilistic Guarantees of Finding Bugs", Burckhardt et al., 2010.) Points are drawn half
// by place and half by time, since a race that can happen once would otherwise drown in the
// loops around it. Some schedules switch at random instead, and some stop the clock.
static void random_plan(const box_t *b, const search_t *search, uint64_t number, plan_t *plan) {
  uint64_t state = mix(search->seed, number);
  *plan = (plan_t){.rule = RULE_PRIORITY, .seed = mix(state, 1)};
  if (!b->points.count) return;
  if (draw(&state, 8) == 0) {
    plan->rule = RULE_WALK;
    plan->walk = 1u << (1 + draw(&state, 9));
    return;
  }
  plan->alarms = 1;
  while (plan->alarms < MAX_ALARMS && draw(&state, 2)) plan->alarms++;
  for (uint32_t i = 0; i < plan->alarms; i++) {
    uint32_t point = (uint32_t)draw(&state, b->points.count);
    if (draw(&state, 2)) {
      uint64_t hit = draw(&state, search->total_hits);
      for (point = 0; hit > b->points.list[point].hits; point++) hit -= b->points.list[point].hits + 1;
    }
    uint64_t hits = b->points.list[point].hits + 1;  // some are met only in other schedules
    if (draw(&state, 2)) hits = 1 + draw(&state, hits);
    plan->alarm[i].point = point;
    plan->alarm[i].hit = 1 + draw(&state, hits);
    if (draw(&state, 8) == 0) {
      plan->alarm[i].delay = 10000ull << draw(&state, 21);  // 10 us to 10 s
    }
  }
}

static void prepare_plan(box_t *b, const void *context, uint64_t job) {
  const search_t *search = context;
  uint64_t number = search->first + job;
  plan_t plan = {.rule = RULE_ORDER, .alarms = 1};
  if (number == 0) {
    schedule_follow_default(&b->m->schedule);
    return;
  }
  if (number <= b->single_count) {
    plan.alarm[0].point = b->singles[number - 1].point;
    plan.alarm[0].hit = b->singles[number - 1].hit;
  } else {
    random_plan(b, search, number, &plan);
  }
  schedule_follow_plan(&b->m->schedule, &plan);
}

static bool accept_failure(const void *context, const outcome_t *o) {
  (void)context;
  return outcome_fails(o);
}

static search_t make_search(const box_t *b, uint64_t seed, uint64_t first) {
  search_t search = {.seed = seed, .first = first};
  for (uint32_t i = 0; i < b->points.count; i++) search.total_hits += b->points.list[i].hits + 1;
  return search;
}

uint64_t explore_search(box_t *b, uint64_t seed, uint64_t first, uint64_t count, outcome_t *outcome) {
  search_t search = make_search(b, seed, first);
  outcome_t *outcomes = shared_memory(count * sizeof *outcomes);
  uint64_t found = run_jobs(b, count, prepare_plan, accept_failure, &search, outcomes);
  if (found < count) *outcome = outcomes[found];
  munmap(outcomes, count * sizeof *outcomes);
  return first + found;
}

// ---- shrinking ----

typedef struct {
  const outcome_t *target;
  const departures_t *all;
  uint32_t parts;         // job i leaves out the i-th of so many parts
  uint32_t keep;          // or: job i keeps only one or two entries
  bool whole;             // or: the only job is the list as it is
} shrink_t;

static void prepare_smaller(box_t *b, const void *context, uint64_t job) {
  static departure_t *list;
  const shrink_t *s = context;
  uint32_t n = s->all->count, count = 0;
  if (!list) list = malloc(n * sizeof *list);
  if (!list) abort();
  if (s->whole) {
    memcpy(list, s->all->list, n * sizeof *list);
    count = n;
  } else if (s->keep == 1) {
    list[count++] = s->all->list[job];
  } else if (s->keep == 2) {
    uint32_t first = 0;
    for (uint64_t row = n - 1; job >= row; row--) job -= row, first++;
    list[count++] = s->all->list[first];
    list[count++] = s->all->list[first + 1 + job];
  } else {
    uint64_t from = job * n / s->parts, to = (job + 1) * n / s->parts;
    for (uint32_t i = 0; i < n; i++)
      if (i < from || i >= to) list[count++] = s->all->list[i];
  }
  schedule_follow_list(&b->m->schedule, list, count);
}

static bool accept_same(const void *context, const outcome_t *o) { return outcome_same(((const shrink_t *)context)->target, o); }

static uint64_t try_smaller(box_t *b, const shrink_t *s, uint64_t jobs) {
  outcome_t *outcomes = shared_memory(jobs * sizeof *outcomes);
  uint64_t found = run_jobs(b, jobs, prepare_smaller, accept_same, s, outcomes);
  munmap(outcomes, jobs * sizeof *outcomes);
  return found;
}

static void remove_range(departures_t *d, uint32_t from, uint32_t to) {
  memmove(d->list + from, d->list + to, (d->count - to) * sizeof *d->list);
  d->count -= to - from;
}

bool explore_shrink(box_t *b, uint64_t seed, uint64_t number, const outcome_t *target, departures_t *result) {
  schedule_t *schedule = &b->m->schedule;
  search_t search = make_search(b, seed, number);
  *result = (departures_t){0};
  if (number == 0) return true;  // fails in the default order

  schedule->record = true;
  machine_restore(b->m, b->start);
  prepare_plan(b, &search, 0);
  outcome_t again = box_run(b);
  schedule->record = false;
  if (!outcome_same(target, &again)) return false;
  departures_t all = {malloc(schedule->log_count * sizeof(departure_t) + 1), schedule->log_count};
  departures_t d = {malloc(schedule->log_count * sizeof(departure_t) + 1), schedule->log_count};
  if (!all.list || !d.list) abort();
  memcpy(all.list, schedule->log, all.count * sizeof *all.list);
  memcpy(d.list, schedule->log, d.count * sizeof *d.list);

  shrink_t s = {.target = target, .all = &d, .parts = 1};
  if (try_smaller(b, &s, 1) == 0) d.count = 0;  // the default order fails too

  // Delta debugging (Zeller and Hildebrandt, 2002): leave out ever smaller parts.
  for (s.parts = 2; d.count > 1;) {
    if (s.parts > d.count) s.parts = d.count;
    uint64_t found = try_smaller(b, &s, s.parts);
    if (found < s.parts) {
      remove_range(&d, (uint32_t)(found * d.count / s.parts), (uint32_t)((found + 1) * d.count / s.parts));
      s.parts = s.parts > 2 ? s.parts - 1 : 2;
    } else if (s.parts >= d.count) {
      break;
    } else {
      s.parts *= 2;
    }
  }

  // Every entry is needed now, but another choice of entries may need fewer.
  s = (shrink_t){.target = target, .all = &all};
  for (s.keep = 1; s.keep <= 2 && d.count > s.keep; s.keep++) {
    uint64_t jobs = s.keep == 1 ? all.count : (uint64_t)all.count * (all.count - 1) / 2;
    if (jobs > 4000) break;
    uint64_t found = try_smaller(b, &s, jobs);
    if (found == jobs) continue;
    d.count = 0;
    if (s.keep == 1) {
      d.list[d.count++] = all.list[found];
    } else {
      uint32_t first = 0;
      for (uint64_t row = all.count - 1; found >= row; row--) found -= row, first++;
      d.list[d.count++] = all.list[first];
      d.list[d.count++] = all.list[first + 1 + found];
    }
  }
  // No delay, or else the shortest one that is long enough, up to a factor of two.
  s = (shrink_t){.target = target, .all = &d, .whole = true};
  for (uint32_t i = 0; i < d.count; i++) {
    uint64_t *delay = &d.list[i].delay, enough = *delay;
    if (!enough) continue;
    *delay = 0;
    if (try_smaller(b, &s, 1) == 0) continue;
    for (*delay = enough / 2; *delay > 1000 && try_smaller(b, &s, 1) == 0; *delay = enough / 2) enough = *delay;
    *delay = enough;
  }
  free(all.list);
  *result = d;
  return true;
}
