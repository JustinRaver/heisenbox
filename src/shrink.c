// Turns a failing schedule into the shortest one that fails in the same way.
#include "search.h"

#define MOST_JOBS 4000
#define MOST_NAMES 32

typedef struct {
  const outcome_t *target;
  const departures_t *all;
  enum { WHOLE, WITHOUT_PART, ONLY_ONE, ONLY_TWO, OTHER_WAY, SINGLE_SWITCH } what;
  uint64_t parts;
  const single_t *singles;
  uint32_t name[MOST_NAMES], names;  // of the threads
} attempt_t;

// One departure leads to another thread, which may make one or two others superfluous.
typedef struct {
  uint32_t first, second;  // to leave out; the same if it is only one
  uint32_t changed, next;
} other_way_t;

static other_way_t other_way(const attempt_t *a, uint64_t job) {
  uint32_t n = a->all->count;
  return (other_way_t){.first = (uint32_t)(job % n), .second = (uint32_t)(job / n % n), .changed = (uint32_t)(job / n / n % n),
                       .next = a->name[job / n / n / n]};
}

static bool try_smaller(box_t *b, void *context, uint64_t job) {
  static departure_t *list;
  const attempt_t *a = context;
  const departure_t *all = a->all->list;
  uint32_t n = a->all->count, count = 0;
  if (!list) list = malloc(n * sizeof *list + 1);
  if (!list) abort();
  if (a->what == WHOLE) {
    memcpy(list, all, n * sizeof *list);
    count = n;
  } else if (a->what == WITHOUT_PART) {
    uint64_t from = job * n / a->parts, to = (job + 1) * n / a->parts;
    for (uint32_t i = 0; i < n; i++)
      if (i < from || i >= to) list[count++] = all[i];
  } else if (a->what == ONLY_ONE) {
    list[count++] = all[job];
  } else if (a->what == ONLY_TWO) {
    uint32_t first = 0;
    for (uint64_t row = n - 1; job >= row; row--) job -= row, first++;
    list[count++] = all[first];
    list[count++] = all[first + 1 + job];
  } else if (a->what == OTHER_WAY) {
    other_way_t o = other_way(a, job);
    if (o.first > o.second || o.changed == o.first || o.changed == o.second || all[o.changed].next == o.next) return false;
    for (uint32_t i = 0; i < n; i++) {
      if (i == o.first || i == o.second) continue;
      list[count] = all[i];
      if (i == o.changed) list[count].next = o.next;
      count++;
    }
  }
  plan_t plan = a->what == SINGLE_SWITCH ? single_plan(a->singles[job]) : (plan_t){.list = list, .count = count};
  outcome_t outcome = box_run(b, &plan);
  return outcome_same(a->target, &outcome);
}

static void remove_range(departures_t *d, uint32_t from, uint32_t to) {
  memmove(d->list + from, d->list + to, (d->count - to) * sizeof *d->list);
  d->count -= to - from;
}

// Delta debugging (Zeller and Hildebrandt, 2002): leaves out ever smaller parts.
static void leave_out(box_t *b, const outcome_t *target, departures_t *d) {
  attempt_t a = {.target = target, .all = d, .what = WITHOUT_PART};
  for (a.parts = 1; d->count;) {
    if (a.parts > d->count) a.parts = d->count;
    uint64_t found = box_run_jobs(b, a.parts, try_smaller, &a);
    if (found < a.parts) {
      remove_range(d, (uint32_t)(found * d->count / a.parts), (uint32_t)((found + 1) * d->count / a.parts));
      a.parts = a.parts > 2 ? a.parts - 1 : 2;
    } else if (a.parts >= d->count) {
      return;
    } else {
      a.parts *= 2;
    }
  }
}

static void go_other_ways(box_t *b, const outcome_t *target, departures_t *d) {
  attempt_t a = {.target = target, .all = d, .what = OTHER_WAY};
  const schedule_t *s = &b->m->schedule;
  outcome_t outcome;
  free(box_record(b, &(plan_t){.list = d->list, .count = d->count}, &outcome).list);
  for (uint32_t i = 0; i < s->thread_count && a.names < MOST_NAMES; i++)
    if (!s->threads[i].system) a.name[a.names++] = s->threads[i].name;
  while (d->count > 1) {
    uint64_t jobs = (uint64_t)d->count * d->count * d->count * a.names;
    uint64_t found = jobs <= MOST_JOBS ? box_run_jobs(b, jobs, try_smaller, &a) : jobs;
    if (found == jobs) return;
    other_way_t o = other_way(&a, found);
    d->list[o.changed].next = o.next;
    if (o.second != o.first) remove_range(d, o.second, o.second + 1);
    remove_range(d, o.first, o.first + 1);
    leave_out(b, target, d);
  }
}

// Every departure is needed now, but another schedule may need fewer: one forced switch, or
// one or two others of the full list.
static void look_elsewhere(const search_t *s, const outcome_t *target, const departures_t *all, departures_t *d) {
  static single_t singles[MOST_JOBS];
  attempt_t a = {.target = target, .all = all, .what = SINGLE_SWITCH, .singles = singles};
  if (d->count > 1) {
    uint64_t jobs = list_singles(s, singles, MOST_JOBS), found = box_run_jobs(s->b, jobs, try_smaller, &a);
    if (found < jobs) {
      outcome_t outcome;
      plan_t plan = single_plan(singles[found]);
      free(d->list);
      *d = box_record(s->b, &plan, &outcome);
    }
  }
  a.what = ONLY_ONE;
  if (d->count > 1 && all->count <= MOST_JOBS) {
    uint64_t found = box_run_jobs(s->b, all->count, try_smaller, &a);
    if (found < all->count) d->list[0] = all->list[found], d->count = 1;
  }
  a.what = ONLY_TWO;
  uint64_t jobs = (uint64_t)all->count * (all->count - 1) / 2;
  if (d->count > 2 && jobs <= MOST_JOBS) {
    uint64_t found = box_run_jobs(s->b, jobs, try_smaller, &a);
    if (found == jobs) return;
    uint32_t first = 0;
    for (uint64_t row = all->count - 1; found >= row; row--) found -= row, first++;
    d->list[0] = all->list[first];
    d->list[1] = all->list[first + 1 + found];
    d->count = 2;
  }
}

// No delay, or else the shortest one that is long enough, up to a factor of two.
static void shorten_delays(box_t *b, const outcome_t *target, departures_t *d) {
  attempt_t a = {.target = target, .all = d, .what = WHOLE};
  for (uint32_t i = 0; i < d->count; i++) {
    uint64_t *delay = &d->list[i].delay, enough = *delay;
    if (!enough) continue;
    *delay = 0;
    if (box_run_jobs(b, 1, try_smaller, &a) == 0) continue;
    for (*delay = enough / 2; *delay > 1000 && box_run_jobs(b, 1, try_smaller, &a) == 0; *delay = enough / 2) enough = *delay;
    *delay = enough;
  }
}

void shrink(const search_t *s, failure_t *failure) {
  box_t *b = s->b;
  coverage_t *coverage = b->m->schedule.coverage;
  b->m->schedule.coverage = NULL;
  departures_t *d = &failure->departures, all = {malloc(d->count * sizeof *d->list + 1), d->count};
  if (!all.list) abort();
  if (d->count) memcpy(all.list, d->list, d->count * sizeof *d->list);
  leave_out(b, &failure->outcome, d);
  go_other_ways(b, &failure->outcome, d);
  if (all.count) look_elsewhere(s, &failure->outcome, &all, d);
  shorten_delays(b, &failure->outcome, d);

  // A departure may name a thread that cannot run then. Writes down what really happens.
  outcome_t outcome;
  departures_t real = box_record(b, &(plan_t){.list = d->list, .count = d->count}, &outcome);
  free(d->list);
  *d = real;
  free(all.list);
  b->m->schedule.coverage = coverage;
}
