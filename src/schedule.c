#include "schedule.h"

#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "machine.h"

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
  p->list[p->count] = (point_t){.page = page, .slot = slot, .rank = OTHER_POINT};
  *at = ++p->count;
  return p->count - 1;
}

const point_t *points_find(const points_t *p, uint64_t page, uint32_t slot) {
  const uint32_t *at = map_get(&p->index, point_key(page, slot));
  return at ? &p->list[*at - 1] : NULL;
}

uint32_t machine_user_code(cpu_t *c, uint32_t slot) {
  const schedule_t *s = &c->m->schedule;
  if (s->coverage) coverage_code(s->coverage, c->page, slot);
  const point_t *p = s->points ? points_find(s->points, c->page->identity, slot) : NULL;
  return p ? (uint32_t)(p - s->points->list) : NO_POINT;
}

// ---- what to follow ----

void schedule_init(schedule_t *s) {
  s->threads = calloc(MAX_THREADS, sizeof *s->threads);
  if (!s->threads) abort();
  s->last = NOBODY;
}

// Forgets all counts. To be called while no run is under way; decoded code has to be flushed.
void schedule_use_points(schedule_t *s, const points_t *points) {
  if (s->tallies) munmap(s->tallies, (size_t)MAX_THREADS * s->point_count * sizeof *s->tallies);
  free(s->totals);
  free(s->contested);
  free(s->armed);
  s->points = points;
  s->point_count = points->count;
  s->tallies = NULL;
  s->totals = calloc(points->count + 1, sizeof *s->totals);
  s->contested = calloc(points->count + 1, sizeof *s->contested);
  s->armed = calloc(points->count + 1, sizeof *s->armed);
  if (!s->totals || !s->contested || !s->armed) abort();
  if (!points->count) return;
  s->tallies = mmap(NULL, (size_t)MAX_THREADS * points->count * sizeof *s->tallies, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANON, -1, 0);
  if (s->tallies == MAP_FAILED) abort();
}

static int64_t random_priority(const schedule_t *s, const thread_t *t) {
  return (int64_t)(mix(s->plan.seed, t->name) >> 2) + 1;
}

// No departure has the count 0. This key stands for the first one of the thread at the point.
#define FIRST 0

static uint64_t departure_key(uint32_t thread, uint32_t why, uint32_t point, uint32_t count) {
  return mix(mix(thread, (uint64_t)why << 32 | point), count);
}

static void index_list(schedule_t *s) {
  const plan_t *plan = &s->plan;
  map_clear(&s->list_index);
  if (plan->count > s->list_cap) {
    s->list_cap = plan->count;
    s->list_later = realloc(s->list_later, s->list_cap * sizeof *s->list_later);
    if (!s->list_later) abort();
  }
  for (uint32_t i = plan->count; i-- > 0;) {
    const departure_t *d = &plan->list[i];
    if (d->count == FIRST) continue;
    *map_put(&s->list_index, departure_key(d->thread, d->why, d->point, d->count)) = i + 1;
    if (d->why != WHY_POINT) continue;
    uint32_t *link = map_put(&s->list_index, departure_key(d->thread, WHY_POINT, d->point, FIRST));
    while (*link && plan->list[*link - 1].count <= d->count) link = &s->list_later[*link - 1];
    s->list_later[i] = *link;
    *link = i + 1;
  }
}

void schedule_follow(schedule_t *s, const plan_t *plan) {
  s->plan = *plan;
  s->log_count = s->switches = s->endings = 0;
  s->choices = s->path = 0;
  s->held = NOBODY;
  s->favoured = 0;
  s->passed = s->rule_over = false;
  s->random = plan->seed;
  s->lowest = 0;
  s->highest = INT64_MAX / 2;
  for (uint32_t i = 0; i < s->thread_count; i++) s->threads[i].priority = random_priority(s, &s->threads[i]);
  if (s->points) memset(s->armed, 0, s->point_count * sizeof *s->armed);
  for (uint32_t i = 0; i < plan->alarms; i++) {
    if (plan->alarm[i].point == NO_POINT) continue;
    s->armed[plan->alarm[i].point] = true;
    if (plan->alarm[i].until != NO_POINT) s->armed[plan->alarm[i].until] = true;
  }
  index_list(s);
}

static tally_t *tally_of(const schedule_t *s, uint32_t thread, uint32_t point) {
  return &s->tallies[(size_t)thread * s->point_count + point];
}

static bool list_is_over(const schedule_t *s) { return s->plan.handover && s->choices >= s->plan.handover; }
static bool rule_applies(const schedule_t *s) { return !s->rule_over && (!s->plan.handover || list_is_over(s)); }

static const departure_t *find_departure(const schedule_t *s, uint32_t thread, uint32_t why, uint32_t point, uint32_t count) {
  if (!s->plan.count || list_is_over(s)) return NULL;
  uint32_t *at = map_get(&s->list_index, departure_key(thread, why, point, count));
  return at ? &s->plan.list[*at - 1] : NULL;
}

// ---- threads ----

thread_t *schedule_find(schedule_t *s, uint64_t task) {
  uint32_t *at = map_get(&s->by_task, task);
  return at && *at ? &s->threads[*at - 1] : NULL;
}

static void thread_created(machine_t *m, const uint64_t *arg) {
  schedule_t *s = &m->schedule;
  if (s->thread_count == MAX_THREADS) {
    m->cpu.surprises = true;
    return;
  }
  thread_t *parent = schedule_find(s, arg[4]);
  thread_t *t = &s->threads[s->thread_count++];
  *t = (thread_t){.task = arg[1], .comm = arg[5], .pid = (int32_t)arg[2], .process = (int32_t)arg[3], .system = arg[2] == 1, .age = m->mapping_count};
  t->parent = parent ? (uint32_t)(parent - s->threads) : NOBODY;
  t->name = (uint32_t)mix(parent ? parent->name : 0, parent ? ++parent->children : 0);
  t->priority = random_priority(s, t);
  *map_put(&s->by_task, t->task) = s->thread_count;
}

// The agent is about to run the test. From here on the box decides.
void schedule_start(schedule_t *s) {
  s->started = true;
  s->older = s->thread_count;
  for (uint32_t i = 0; i < s->thread_count; i++) {
    if (s->threads[i].system) s->last = i;
    s->threads[i].gone = s->threads[i].ended;
  }
}

void schedule_save(const schedule_t *s, schedule_saved_t *saved) {
  *saved = (schedule_saved_t){.threads = malloc(s->thread_count * sizeof *s->threads + 1), .thread_count = s->thread_count, .last = s->last,
                              .started = s->started, .yielded = s->yielded, .woke = s->woke, .begun_at = s->begun_at};
  if (!saved->threads) abort();
  memcpy(saved->threads, s->threads, s->thread_count * sizeof *s->threads);
  memcpy(saved->timers, s->timers, sizeof s->timers);
}

void schedule_restore(schedule_t *s, const schedule_saved_t *saved) {
  if (s->tallies) memset(s->tallies, 0, (size_t)s->thread_count * s->point_count * sizeof *s->tallies);
  if (s->totals) memset(s->totals, 0, s->point_count * sizeof *s->totals);
  if (s->contested) memset(s->contested, 0, s->point_count * sizeof *s->contested);
  memcpy(s->threads, saved->threads, saved->thread_count * sizeof *s->threads);
  s->thread_count = saved->thread_count;
  s->last = saved->last;
  s->runnable = 1;
  s->started = saved->started;
  s->begun_at = s->departed_at = saved->begun_at;
  s->chosen_at = NEVER;
  map_clear(&s->by_task);
  for (uint32_t i = 0; i < s->thread_count; i++) *map_put(&s->by_task, s->threads[i].task) = i + 1;
  memcpy(s->timers, saved->timers, sizeof s->timers);
  s->interrupted = false;
  s->yielded = saved->yielded;
  s->woke = saved->woke;
  s->delay = 0;
}

static void timer_started(machine_t *m, thread_t *t, uint64_t ns) {
  schedule_t *s = &m->schedule;
  if (t) t->alarm = true, t->alarm_at = m->cpu.stretches;
  if (!s->started || !ns) return;
  uint64_t *longest = &s->timers[63 - __builtin_clzll(ns)];
  if (ns > *longest) *longest = ns;
}

static void take_note(machine_t *m, const uint64_t *arg) {
  schedule_t *s = &m->schedule;
  thread_t *t = schedule_find(s, arg[1]);
  switch (arg[0]) {
    case EVENT_FORK: thread_created(m, arg); break;
    case EVENT_EXIT:
      if (t) t->ended = ++s->endings, t->end_code = (int64_t)arg[2], t->end_pc = arg[3];
      break;
    case EVENT_WAKE:
      if (t && !t->system) s->woke = true;
      break;
    case EVENT_YIELD: s->yielded = true; break;
    case EVENT_TIMER: timer_started(m, t, arg[2]); break;
    case EVENT_EXEC: machine_program_started(m, t); break;
    case EVENT_MMAP: machine_program_mapped(m, t, arg[2], arg[3], arg[4], arg[5]); break;
    case EVENT_CLOCK: m->clock_page = arg[2]; break;
  }
}

void schedule_event(machine_t *m, const uint64_t *arg) {
  if (arg[0] < EVENT_FREE) take_note(m, arg);
  if (m->observer && m->observer->event) m->observer->event(m->observer, m, arg);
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

static uint32_t kind_of(const schedule_t *s, uint32_t name) {
  const uint32_t *kind = map_get(&s->kinds, name);
  return kind ? *kind : name;
}

static uint32_t others_of_kind(const schedule_t *s, const uint32_t *runnable, uint32_t n, uint32_t kind, uint32_t *some) {
  uint32_t count = 0;
  for (uint32_t i = 0; i < n; i++)
    if (runnable[i] != s->last && kind_of(s, s->threads[runnable[i]].name) == kind) some[count++] = runnable[i];
  return count;
}

// First draws a kind and then a thread of that kind. Otherwise a hundred equal workers would
// hide the one thread that does something else.
static uint32_t random_other(schedule_t *s, const uint32_t *runnable, uint32_t n) {
  uint32_t kinds = 0, kind[n], some[n];
  for (uint32_t i = 0; i < n; i++) {
    if (runnable[i] == s->last) continue;
    uint32_t k = 0, own = kind_of(s, s->threads[runnable[i]].name);
    while (k < kinds && kind[k] != own) k++;
    if (k == kinds) kind[kinds++] = own;
  }
  if (!kinds) return s->last;
  uint32_t count = others_of_kind(s, runnable, n, kind[next_random(&s->random) % kinds], some);
  return some[next_random(&s->random) % count];
}

static uint32_t find_wanted(const schedule_t *s, const uint32_t *runnable, uint32_t n) {
  uint32_t some[n], wanted = s->passed ? s->threads[s->held].name : s->favoured;
  for (uint32_t i = 0; i < n; i++)
    if (s->threads[runnable[i]].name == wanted) return runnable[i];
  uint32_t count = wanted && !s->passed ? others_of_kind(s, runnable, n, kind_of(s, wanted), some) : 0;
  return count ? next_in_order(some, count, s->last) : NOBODY;
}

static uint32_t follow_rule(schedule_t *s, const uint32_t *runnable, uint32_t n, enum why why, bool gives_way, uint32_t dull) {
  uint32_t found = find_wanted(s, runnable, n);
  if (found != NOBODY) {
    if (gives_way && found != s->held) s->threads[s->last].priority = --s->lowest;
    s->threads[found].priority = ++s->highest;
    return found;
  }
  for (uint32_t i = 0; i < s->plan.alarms; i++) {
    if (s->plan.alarm[i].point != NO_POINT || s->plan.alarm[i].hit != s->choices) continue;
    uint32_t other = random_other(s, runnable, n);  // it stays ahead, or the next choice would undo this one
    if (other != s->last) s->threads[s->last].priority = --s->lowest;
    s->threads[other].priority = ++s->highest;
    return other;
  }
  if (!rule_applies(s)) return dull;
  if (s->plan.rule == RULE_PRIORITY) {
    if (gives_way) s->threads[s->last].priority = --s->lowest;
    uint32_t best = runnable[0];
    for (uint32_t i = 1; i < n; i++)
      if (s->threads[runnable[i]].priority > s->threads[best].priority) best = runnable[i];
    return best;
  }
  if (s->plan.rule == RULE_ORDER && why != WHY_POINT) return dull;
  if (s->plan.rule == RULE_ORDER && !s->plan.seed) return next_in_order(runnable, n, s->last);
  if (!gives_way && why != WHY_BLOCK && next_random(&s->random) % 4) return s->last;
  return random_other(s, runnable, n);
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
  *made = (choice_t){.why = why, .from = s->last, .dull = runnable[0], .next = next_in_order(runnable, n, s->last)};
  if (why == WHY_TICK) last->ticks++;
  if (n == 1) {
    // Nothing to choose, but being stopped takes time as well.
    if (s->record && s->interrupted)
      log_departure(s, (departure_t){last->name, last->name, WHY_POINT, s->point, tally_of(s, s->last, s->point)->hits, s->delay});
    return runnable[0];
  }

  if (!s->begun_at) s->begun_at = m->cpu.icount;
  if (m->cpu.icount >= s->rule_end) s->rule_over = true;
  s->choices++;
  bool gives_way = why == WHY_POINT || why == WHY_YIELD || (why == WHY_TICK && last->ticks >= SPINNING);
  uint32_t dull = can_go_on && (!gives_way || why == WHY_POINT) ? s->last : made->next;

  uint32_t count = why == WHY_POINT ? tally_of(s, s->last, s->point)->hits : ++last->met[why];
  uint32_t point = why == WHY_POINT ? s->point : 0, choice = dull;
  const departure_t *d = find_departure(s, last->name, why, point, count);
  if (!d) choice = follow_rule(s, runnable, n, why, gives_way, dull);
  else if (why == WHY_POINT) choice = made->next;  // in case d->next cannot run
  for (uint32_t i = 0; d && i < n; i++)
    if (s->threads[runnable[i]].name == d->next) choice = runnable[i];
  s->path = mix(s->path, mix(departure_key(last->name, why, point, count), s->threads[choice].name));
  if (choice != dull || why == WHY_POINT) s->departed_at = m->cpu.icount;
  if (s->record && (choice != dull || why == WHY_POINT))
    log_departure(s, (departure_t){last->name, s->threads[choice].name, why, point, count, why == WHY_POINT ? s->delay : 0});
  made->dull = dull;
  return choice;
}

bool schedule_has_alarm(const machine_t *m, uint32_t thread) {
  const schedule_t *s = &m->schedule;
  const thread_t *t = &s->threads[thread];
  bool went_on = thread == s->last && m->cpu.stretches > s->chosen_at && m->cpu.stretches > t->alarm_at;
  return t->alarm && !t->ended && !went_on;
}

int64_t schedule_choose(machine_t *m, uint64_t pa, uint64_t count) {
  schedule_t *s = &m->schedule;
  uint32_t runnable[count];
  uint64_t tasks[count];
  if (!s->started || s->last == NOBODY || !count || !cpu_read_physical(&m->cpu, pa, tasks, count * 8)) return -1;
  s->threads[s->last].alarm = schedule_has_alarm(m, s->last);
  s->chosen_at = NEVER;
  for (uint64_t i = 0; i < count; i++) {
    const thread_t *t = schedule_find(s, tasks[i]);
    if (!t || t->system) return (int64_t)i;
    runnable[i] = (uint32_t)(t - s->threads);
  }
  choice_t made;
  uint32_t chosen = choose(m, runnable, (uint32_t)count, &made);
  made.to = chosen;
  if (chosen != s->last) {
    s->switches++;
    s->threads[chosen].ticks = 0;
  }
  if (chosen == s->held || s->passed) s->held = NOBODY;
  s->passed = false;
  s->favoured = 0;
  s->runnable = (uint32_t)count;
  s->last_choice = machine_time(m);
  s->chosen_at = m->cpu.stretches;
  if (m->observer && m->observer->choice) m->observer->choice(m->observer, m, &made);
  s->last = chosen;
  s->interrupted = s->yielded = s->woke = false;
  s->delay = 0;
  for (uint64_t i = 0; i < count; i++)
    if (runnable[i] == chosen) return (int64_t)i;
  return -1;
}

// ---- points, met by the processor ----

// The eight bytes that the instruction at a point is about to touch.
static uint32_t touched_place(cpu_t *c, const behind_t *b, const op_t *op) {
  if (b->touch == TOUCH_KERNEL) return NOBODY;
  uint64_t va = c->x[op->rs1] + (b->touch == TOUCH_ATOMIC ? 0 : (uint64_t)(int64_t)op->imm), pa;
  const tlb_entry_t *e = &c->data->read[TLB_INDEX(va)];
  if (e->tag == (va & PAGE_MASK)) return (uint32_t)((va + e->add - (uint64_t)c->ram) >> 3);
  return cpu_translate_quiet(c, c->satp, va, &pa) ? (uint32_t)((pa - RAM_BASE) >> 3) : NOBODY;
}

// The instruction at the point is about to be executed.
static void note_touch(cpu_t *c, const behind_t *b, const op_t *op, uint32_t thread) {
  coverage_t *v = c->m->schedule.coverage;
  if (b->touch == TOUCH_KERNEL) {
    // All calls touch one place, so that every change of threads between two of them counts.
    coverage_touch(v, NEVER, thread, UINT32_MAX - (uint32_t)c->x[17], true);
    return;
  }
  uint32_t place = touched_place(c, b, op);
  if (place != NOBODY) coverage_touch(v, place, thread, b->point, b->touch != TOUCH_READ);
}

// The departure of the list at this hit, or null.
static const departure_t *count_hit(schedule_t *s, uint32_t self, uint32_t point) {
  tally_t *t = tally_of(s, self, point);
  uint32_t hit = ++t->hits, name = s->threads[self].name;
  if (hit == 1) {
    const departure_t *first = find_departure(s, name, WHY_POINT, point, FIRST);
    t->stop = first ? first->count : 0;
  }
  if (hit != t->stop) return NULL;
  const departure_t *d = find_departure(s, name, WHY_POINT, point, hit);
  uint32_t later = d ? s->list_later[d - s->plan.list] : 0;
  t->stop = later ? s->plan.list[later - 1].count : 0;
  return d;
}

// Whether the plan wants the thread to give way here, and how much time shall pass.
static bool is_stop(schedule_t *s, uint32_t self, uint32_t point, uint32_t place, uint64_t *delay) {
  uint64_t total = ++s->totals[point], contested = s->contested[point] += s->runnable > 1;
  const departure_t *d = count_hit(s, self, point);
  if (s->passed) return true;
  if (d) {
    *delay = d->delay;
    return true;
  }
  if (s->armed[point]) {
    // The thread still has to execute this instruction. It is stopped at the next point.
    bool same_place = s->held_at == place || s->held_at == NOBODY || place == NOBODY;  // nobody knows what a system call touches
    if (s->held != NOBODY && s->held != self && s->until == point && same_place) s->passed = true;
    for (uint32_t i = 0; i < s->plan.alarms; i++) {
      if (s->plan.alarm[i].point != point) continue;
      if (s->plan.alarm[i].delay ? s->plan.alarm[i].hit != total : s->plan.alarm[i].hit != contested || s->runnable < 2) continue;
      *delay = s->plan.alarm[i].delay;
      s->favoured = s->plan.alarm[i].next;
      if (s->plan.alarm[i].until != NO_POINT && s->held == NOBODY) {
        s->held = self;
        s->held_at = place;
        s->until = s->plan.alarm[i].until;
      }
      return true;
    }
  }
  if (s->plan.rule != RULE_WALK || !rule_applies(s) || s->points->list[point].rank > s->plan.walk_rank) return false;
  if (next_random(&s->random) % s->plan.walk) return false;
  *delay = s->plan.pause;
  return true;
}

bool machine_point(cpu_t *c, const behind_t *b, const op_t *op, uint64_t pc) {
  schedule_t *s = &c->m->schedule;
  if (!s->begun_at) return false;
  thread_t *t = &s->threads[s->last];
  if (t->task != c->sscratch && !(t = schedule_find(s, c->sscratch))) return false;
  if (t->system) return false;
  uint32_t self = (uint32_t)(t - s->threads);
  if (t->resume_at == pc) {
    t->resume_at = 0;
  } else {
    uint64_t delay = 0;
    if (is_stop(s, self, b->point, s->armed[b->point] ? touched_place(c, b, op) : NOBODY, &delay)) {
      t->resume_at = pc;
      s->interrupted = true;
      s->point = b->point;
      s->delay = delay;
      return true;
    }
  }
  if (s->coverage) note_touch(c, b, op, self);
  return false;
}
