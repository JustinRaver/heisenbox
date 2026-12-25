// Turns a failing schedule into the shortest one that fails in the same way.
#include "search.h"

#include <sys/mman.h>

#define MOST_JOBS 4000
#define MOST_NAMES 32
#define LEAST_WORK 50000000000ull  // instructions that may be spent even if the search took less
#define LEAST_ATTEMPTS 300         // the same, for failures that take long
#define LONG 200                   // departures. It takes many attempts to leave out most of them.
#define BATCH 256                  // attempts, between two looks at what they have cost
#define SHORTEST 1000ull           // nanoseconds that a departure may take if it has to take time at all
#define NOT_FOUND UINT64_MAX

typedef struct {
  const outcome_t *target;
  const departures_t *all;
  enum { WITHOUT_PART, ONLY_ONE, ONLY_TWO, OTHER_WAY, SINGLE_SWITCH, FEW_SWITCHES, SHORTER_DELAY } what;
  uint64_t parts, from;    // the list is cut into so many parts; the first one to leave out
  uint32_t delayed;        // the departure whose delay is to be shorter
  const single_t *singles;
  const search_t *search;
  uint32_t name[MOST_NAMES], names;  // of the threads
  uint64_t before;         // jobs of earlier batches
  uint64_t *cost;          // instructions that each job of this batch has taken, in shared memory; or null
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

// None at all comes first, then one that is always twice as long.
static uint64_t shorter_delay(uint64_t job) { return job ? SHORTEST << (job - 1) : 0; }

static plan_t other_schedule(const attempt_t *a, uint64_t job) {
  return a->what == SINGLE_SWITCH ? single_plan(a->singles[job]) : few_switches(a->search, job);
}

static bool try_smaller(box_t *b, void *context, uint64_t job) {
  static departure_t *list;
  const attempt_t *a = context;
  uint64_t *cost = a->cost ? &a->cost[job] : NULL;
  if (cost) *cost = 0;
  job += a->before;
  const departure_t *all = a->all->list;
  uint32_t n = a->all->count, count = 0;
  list = realloc(list, n * sizeof *list + 1);
  if (!list) abort();
  if (a->what == SHORTER_DELAY) {
    memcpy(list, all, n * sizeof *list);
    list[a->delayed].delay = shorter_delay(job);
    count = n;
  } else if (a->what == WITHOUT_PART) {
    uint64_t part = (a->from + job) % a->parts, from = part * n / a->parts, to = (part + 1) * n / a->parts;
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
    if (all[o.changed].why == WHY_POINT && all[o.changed].thread == o.next) return false;  // no departure
    for (uint32_t i = 0; i < n; i++) {
      if (i == o.first || i == o.second) continue;
      list[count] = all[i];
      if (i == o.changed) list[count].next = o.next;
      count++;
    }
  }
  bool is_other = a->what == SINGLE_SWITCH || a->what == FEW_SWITCHES;
  plan_t plan = is_other ? other_schedule(a, job) : (plan_t){.list = list, .count = count};
  outcome_t outcome = box_run(b, &plan);
  if (cost) *cost = outcome.instructions - b->skipped;
  return outcome_same(a->target, &outcome);
}

// The effort is counted in instructions, not in seconds, so that the result is the same on
// every computer.
typedef struct {
  box_t *b;
  uint64_t each, left;     // what a run like the target costs, and what may still be spent
  uint64_t *cost;
} effort_t;

// Returns the lowest job that fails like the target. Spends about a part of the effort at most.
static uint64_t try_jobs(effort_t *e, uint64_t jobs, attempt_t *a, uint64_t part) {
  uint64_t may_spend = e->left / part, usual = e->each, batch;
  a->cost = e->cost;
  for (a->before = 0; a->before < jobs && may_spend; a->before += batch) {
    batch = may_spend / usual + 1;
    if (batch > BATCH) batch = BATCH;
    if (batch > jobs - a->before) batch = jobs - a->before;
    uint64_t found = box_run_jobs(e->b, batch, try_smaller, a), spent = 0;
    for (uint64_t i = 0; i < batch && i <= found; i++) spent += e->cost[i];
    usual = spent / batch + 1;
    if (spent > may_spend) spent = may_spend;
    may_spend -= spent;
    e->left -= spent;
    if (found < batch) return a->before + found;
  }
  return NOT_FOUND;
}

static void remove_range(departures_t *d, uint32_t from, uint32_t to) {
  memmove(d->list + from, d->list + to, (d->count - to) * sizeof *d->list);
  d->count -= to - from;
}

// Delta debugging (Zeller and Hildebrandt, 2002): leaves out ever smaller parts. After a
// success it goes on with the next part. The earlier ones have their turn again after the last.
static void leave_out(effort_t *e, const outcome_t *target, departures_t *d) {
  attempt_t a = {.target = target, .all = d, .what = WITHOUT_PART};
  for (a.parts = 1; d->count && e->left;) {
    if (a.parts > d->count) a.parts = d->count;
    uint64_t found = try_jobs(e, a.parts, &a, 1);
    if (found != NOT_FOUND) {
      uint64_t part = (a.from + found) % a.parts;
      remove_range(d, (uint32_t)(part * d->count / a.parts), (uint32_t)((part + 1) * d->count / a.parts));
      a.parts = a.parts > 2 ? a.parts - 1 : 2;
      a.from = part % a.parts;
    } else if (a.parts >= d->count) {
      return;
    } else {
      a.parts *= 2;
      a.from = 0;
    }
  }
}

static void go_other_ways(effort_t *e, const outcome_t *target, departures_t *d) {
  attempt_t a = {.target = target, .all = d, .what = OTHER_WAY};
  const schedule_t *s = &e->b->m->schedule;
  outcome_t outcome;
  free(box_record(e->b, &(plan_t){.list = d->list, .count = d->count}, &outcome).list);
  for (uint32_t i = 0; i < s->thread_count && a.names < MOST_NAMES; i++)
    if (!s->threads[i].system) a.name[a.names++] = s->threads[i].name;
  while (d->count > 1) {
    uint64_t jobs = (uint64_t)d->count * d->count * d->count * a.names;
    uint64_t found = jobs <= MOST_JOBS ? try_jobs(e, jobs, &a, 1) : NOT_FOUND;
    if (found == NOT_FOUND) return;
    other_way_t o = other_way(&a, found);
    d->list[o.changed].next = o.next;
    if (o.second != o.first) remove_range(d, o.second, o.second + 1);
    remove_range(d, o.first, o.first + 1);
    leave_out(e, target, d);
  }
}

// Most failures need a single departure, so this is worth a try before all others.
static bool one_is_enough(effort_t *e, const outcome_t *target, departures_t *d) {
  attempt_t a = {.target = target, .all = d, .what = ONLY_ONE};
  uint64_t found = d->count <= MOST_JOBS && d->count <= e->left / e->each / 2 ? try_jobs(e, d->count, &a, 1) : NOT_FOUND;
  if (found == NOT_FOUND) return false;
  d->list[0] = d->list[found];
  d->count = 1;
  return true;
}

static bool try_others(effort_t *e, uint64_t jobs, attempt_t *a, departures_t *d) {
  uint64_t found = try_jobs(e, jobs, a, d->count > LONG ? 4 : 1);
  if (found == NOT_FOUND) return false;
  outcome_t outcome;
  plan_t plan = other_schedule(a, found);
  free(d->list);
  *d = box_record(e->b, &plan, &outcome);
  return true;
}

// Another schedule may need fewer departures: the default order with one forced switch.
static bool one_switch_is_enough(effort_t *e, const search_t *s, const outcome_t *target, departures_t *d) {
  static single_t singles[MOST_JOBS];
  attempt_t a = {.target = target, .all = d, .what = SINGLE_SWITCH, .singles = singles};
  return try_others(e, list_singles(s, singles, MOST_JOBS), &a, d);
}

// Among thousands of departures nearly every one can matter, because each one changes how far the
// threads get until the next. But most failures do not need so many.
static void look_for_few(effort_t *e, const search_t *s, const outcome_t *target, departures_t *d) {
  attempt_t a = {.target = target, .all = d, .what = FEW_SWITCHES, .search = s};
  try_others(e, MOST_JOBS, &a, d);
}

// Every departure is needed now, but two others of the full list may be enough.
static void look_for_two(effort_t *e, const outcome_t *target, const departures_t *all, departures_t *d) {
  attempt_t a = {.target = target, .all = all, .what = ONLY_TWO};
  uint64_t jobs = (uint64_t)all->count * (all->count - 1) / 2;
  if (d->count > 2 && jobs <= MOST_JOBS) {
    uint64_t found = try_jobs(e, jobs, &a, 1);
    if (found == NOT_FOUND) return;
    uint32_t first = 0;
    for (uint64_t row = all->count - 1; found >= row; row--) found -= row, first++;
    d->list[0] = all->list[first];
    d->list[1] = all->list[first + 1 + found];
    d->count = 2;
  }
}

static void shorten_delays(effort_t *e, const outcome_t *target, departures_t *d) {
  attempt_t a = {.target = target, .all = d, .what = SHORTER_DELAY};
  for (; a.delayed < d->count; a.delayed++) {
    uint64_t *delay = &d->list[a.delayed].delay, jobs = 0;
    while (shorter_delay(jobs) < *delay) jobs++;
    uint64_t found = try_jobs(e, jobs, &a, 1);
    if (found != NOT_FOUND) *delay = shorter_delay(found);
  }
}

static departures_t copy_of(const departures_t *d) {
  departures_t copy = {malloc(d->count * sizeof *d->list + 1), d->count};
  if (!copy.list) abort();
  if (d->count) memcpy(copy.list, d->list, d->count * sizeof *d->list);
  return copy;
}

static departures_t shortest(const search_t *s, const outcome_t *target, const departures_t *all) {
  box_t *b = s->b;
  departures_t d = copy_of(all);
  uint64_t each = target->instructions < b->instruction_limit ? target->instructions : b->instruction_limit;
  effort_t e = {.b = b, .each = each - b->skipped + 1, .cost = shared_memory(BATCH * sizeof *e.cost)};
  e.left = s->instructions > LEAST_WORK ? s->instructions : LEAST_WORK;
  if (e.left < LEAST_ATTEMPTS * e.each) e.left = LEAST_ATTEMPTS * e.each;
  bool is_long = d.count > LONG;
  if (!one_is_enough(&e, target, &d) && !(is_long && one_switch_is_enough(&e, s, target, &d))) {
    if (is_long) look_for_few(&e, s, target, &d);
    leave_out(&e, target, &d);
    go_other_ways(&e, target, &d);
    if (d.count > 1 && (is_long || !one_switch_is_enough(&e, s, target, &d))) look_for_two(&e, target, all, &d);
  }
  if (e.left < BATCH * e.each) e.left = BATCH * e.each;
  if (d.count <= LONG) shorten_delays(&e, target, &d);
  munmap(e.cost, BATCH * sizeof *e.cost);

  // A departure may name a thread that cannot run then. Writes down what really happens.
  outcome_t outcome;
  departures_t real = box_record(b, &(plan_t){.list = d.list, .count = d.count}, &outcome);
  free(d.list);
  return real;
}

void shrink(const search_t *s, failure_t *failure) {
  box_t *b = s->b;
  coverage_t *coverage = b->m->schedule.coverage;
  b->m->schedule.coverage = NULL;
  departures_t all = failure->departures;
  uint64_t limit = b->instruction_limit;
  bool hangs = failure->outcome.reason != STOP_EXIT;
  // An attempt that takes much longer than the failure does not lead to it, but it may never end.
  if (hangs) box_expect_hang(b);
  else box_expect_end(b, failure->outcome.instructions);
  departures_t d = shortest(s, &failure->outcome, &all);
  if (hangs) {
    // The attempts were short, so what they took for a hang can be slow. The result has to hang.
    b->instruction_limit = limit;
    outcome_t outcome = box_run(b, &(plan_t){.list = d.list, .count = d.count});
    if (outcome_same(&failure->outcome, &outcome)) {
      box_expect_hang(b);
    } else {
      free(d.list);
      d = shortest(s, &failure->outcome, &all);
    }
  } else {
    b->instruction_limit = limit;
  }
  free(all.list);
  failure->departures = d;
  b->m->schedule.coverage = coverage;
}
