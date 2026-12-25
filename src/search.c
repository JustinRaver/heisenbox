#include "search.h"

#include <sys/mman.h>

#include "profile.h"

#define MOST_JOBS 1024
#define MOST_LOGGED 4096
#define MOST_NEWS 1024
#define FIRST_ONES 4       // schedules that are always kept and profiled, the default order among them
#define MOSTLY_RANDOM 256  // so many schedules pass before there is much to vary
#define MOSTLY_SINGLE 512  // among so many, every second one has a single switch, later every fourth
#define TRACE_COST 8       // a traced instruction takes about as long as so many plain ones
#define WORK 4000000000ull // instructions in one generation, if it does not reach MOST_JOBS

static uint64_t draw(uint64_t *state, uint64_t below) { return mix(0x5851f42d4c957f2dull, ++*state) % below; }

// ---- points and pairs ----

static void add_pair(search_t *s, struct pair pair) {
  uint32_t *known = map_put(&s->pair_index, (uint64_t)pair.point << 32 | pair.until);
  if (*known) {
    if (pair.open && !s->pairs[*known - 1].open) s->pairs[*known - 1] = pair;
    return;
  }
  if (s->pair_count == s->pair_cap) {
    s->pair_cap = s->pair_cap ? s->pair_cap * 2 : 1024;
    s->pairs = realloc(s->pairs, s->pair_cap * sizeof *s->pairs);
    if (!s->pairs) abort();
  }
  s->pairs[s->pair_count++] = pair;
  *known = s->pair_count;
}

static bool seen(const search_t *s, const struct pair *p) {
  for (int how = 0; how < MEETINGS; how++)
    if (s->seen[coverage_index(p->until, p->point, (enum meeting)how, true)]) return true;
  return false;
}

static void list_unseen(search_t *s) {
  if (s->unseen_cap < s->pair_count) {
    s->unseen_cap = s->pair_cap;
    s->unseen = realloc(s->unseen, s->unseen_cap * sizeof *s->unseen);
    if (!s->unseen) abort();
  }
  const point_t *point = s->b->points.list;
  s->unseen_count = 0;
  for (int own = 1; own >= 0; own--) {
    for (uint32_t i = 0; i < s->pair_count; i++) {
      const struct pair *p = &s->pairs[i];
      bool is_own = point[p->point].rank == OWN_POINT && point[p->until].rank == OWN_POINT;
      if (p->open && is_own == own && !seen(s, p)) s->unseen[s->unseen_count++] = i;
    }
    if (own) s->unseen_own = s->unseen_count;
  }
}

static void hits_resize(hits_t *h, uint32_t points) {
  h->total = realloc(h->total, points * sizeof *h->total + 1);
  h->contested = realloc(h->contested, points * sizeof *h->contested + 1);
  if (!h->total || !h->contested) abort();
  for (uint32_t i = h->points; i < points; i++) h->total[i] = h->contested[i] = 0;
  h->points = points;
}

static uint16_t clip(uint64_t n) { return n < UINT16_MAX ? (uint16_t)n : UINT16_MAX; }

static void hits_raise(hits_t *h, const uint16_t *total, const uint16_t *contested) {
  for (uint32_t i = 0; i < h->points; i++) {
    if (total[i] > h->total[i]) h->total[i] = total[i];
    if (contested[i] > h->contested[i]) h->contested[i] = contested[i];
  }
}

// To be called when there are new ones, or other ranks.
static void count_singles(search_t *s) {
  s->singles = 0;
  memset(s->single, 0, sizeof s->single);
  for (uint32_t i = 0; i < s->in_order.points; i++) {
    uint32_t *highest = &s->single[s->b->points.list[i].rank].highest;
    s->singles += (uint64_t)s->in_order.contested[i] * s->kinds + (s->pauses ? s->in_order.total[i] : 0);
    if (s->in_order.total[i] > *highest) *highest = s->in_order.total[i];
  }
}

// The set of points has grown. One plain run in the default order installs the new ones and
// counts how often each is met there.
static void use_points(search_t *s) {
  box_t *b = s->b;
  schedule_t *schedule = &b->m->schedule;
  uint32_t count = b->points.count;
  schedule_use_points(schedule, &b->points);
  cpu_flush_code(&b->m->cpu);
  box_run(b, &(plan_t){0});
  hits_resize(&s->in_order, count);
  hits_resize(&s->most, count);
  for (uint32_t i = 0; i < count; i++) {
    s->in_order.total[i] = clip(schedule->totals[i]);
    s->in_order.contested[i] = clip(schedule->contested[i]);
  }
  hits_raise(&s->most, s->in_order.total, s->in_order.contested);
  count_singles(s);
}

static void add_kind(search_t *s, uint32_t thread, uint32_t kind) {
  uint32_t *known = map_put(&s->b->m->schedule.kinds, thread), i = 0;
  if (*known) return;
  *known = kind;
  while (i < s->kinds && s->kind[i] != kind) i++;
  if (i < s->kinds || i == MOST_KINDS) return;
  s->kind[s->kinds++] = kind;
  count_singles(s);
}

// When a timer expires while a thread is stopped, another one may go on.
static void learn_timers(search_t *s, const uint64_t *timers) {
  uint32_t before = s->pauses;
  for (int i = 0; i < TIMERS; i++)
    if (timers[i] > s->timers[i]) s->timers[i] = timers[i];
  s->pauses = 0;
  for (int i = TIMERS - 1; i >= 0 && s->pauses < MOST_PAUSES; i--) {
    uint64_t pause = s->timers[i] + s->timers[i] / 8 + 10000;
    if (s->timers[i] && pause <= s->longest_pause) s->pause[s->pauses++] = pause;
  }
  if (s->pauses != before) count_singles(s);
}

static bool profile_job(box_t *b, void *context, uint64_t job) {
  struct {
    const plan_t *plans;
    files_t *files;
    profile_t *results;
  } *c = context;
  profile_run(b, &c->plans[job], c->files, &c->results[job]);
  return false;
}

static void profile(search_t *s, const plan_t *plans, uint32_t count) {
  profile_t *results = shared_memory(count * sizeof *results);
  box_run_jobs(s->b, count, profile_job, &(struct { const plan_t *plans; files_t *files; profile_t *results; }){plans, &s->files, results});
  points_t *points = &s->b->points;
  uint32_t before = points->count;
  static uint32_t number[MOST_FOUND_POINTS];
  for (uint32_t i = 0; i < count; i++) {
    const profile_t *p = &results[i];
    for (uint32_t k = 0; k < p->point_count; k++) number[k] = points_add(points, p->points[k].page, p->points[k].slot);
    for (uint32_t k = 0; k < p->pair_count; k++) {
      uint32_t first = number[p->pairs[k].first], second = number[p->pairs[k].second];
      add_pair(s, (struct pair){.point = first, .until = second, .next = p->pairs[k].second_by, .open = p->pairs[k].open});
      add_pair(s, (struct pair){.point = second, .until = first, .next = p->pairs[k].first_by, .open = p->pairs[k].open});
    }
  }
  for (uint32_t i = 0; i < count; i++)
    for (uint32_t k = 0; k < results[i].thread_count; k++) add_kind(s, results[i].threads[k].name, results[i].threads[k].kind);
  if (points->count > before || !before) use_points(s);
  bool changed = false;
  for (uint32_t i = 0; i < count; i++)
    for (uint32_t k = 0; k < results[i].point_count; k++) {
      uint32_t number = points_add(points, results[i].points[k].page, results[i].points[k].slot);
      uint16_t hits = clip(results[i].points[k].hits);
      if (hits > s->most.total[number]) s->most.total[number] = hits;
      point_t *point = &points->list[number];
      point->own |= results[i].points[k].own;
      if (results[i].points[k].rank < point->rank) point->rank = results[i].points[k].rank, changed = true;
    }
  if (changed) count_singles(s);
  munmap(results, count * sizeof *results);
}

// ---- single switches ----

plan_t single_plan(single_t single) {
  return (plan_t){.alarms = 1, .alarm[0] = {.point = single.point, .hit = single.hit, .until = NO_POINT, .next = single.next, .delay = single.pause}};
}

// The variants of a switch are the kinds of threads and a pause. Returns false if there is no
// such switch in the default order.
static uint32_t variants(const search_t *s) { return s->kinds + (s->pauses > 0); }

static bool make_single(const search_t *s, uint32_t point, uint32_t hit, uint32_t variant, single_t *single) {
  bool paused = variant >= s->kinds;
  if ((paused ? s->in_order.total : s->in_order.contested)[point] < hit) return false;
  *single = (single_t){.point = point, .hit = hit};
  if (paused) single->pause = s->pause[0];
  else single->next = s->kind[variant];
  return true;
}

uint64_t list_singles(const search_t *s, single_t *list, uint64_t most) {
  uint64_t count = 0;
  for (enum rank rank = 0; rank < RANKS; rank++)
    for (uint32_t hit = 1; hit <= s->single[rank].highest; hit++)
      for (uint32_t v = 0; v < variants(s); v++)
        for (uint32_t i = 0; i < s->in_order.points && count < most; i++)
          if (s->b->points.list[i].rank == rank && make_single(s, i, hit, v, &list[count])) count++;
  return count;
}

static uint64_t single_key(single_t single) {
  return mix(mix(single.point, single.hit), single.pause ? 64 - (uint64_t)__builtin_clzll(single.pause) : (uint64_t)single.next << 32);
}

static bool next_of_rank(search_t *s, enum rank rank, single_t *single) {
  uint32_t *level = &s->single[rank].level, *i = &s->single[rank].cursor;
  for (; *level < s->single[rank].highest * variants(s); ++*level, *i = 0)
    for (; *i < s->in_order.points; ++*i)
      if (s->b->points.list[*i].rank == rank && make_single(s, *i, *level / variants(s) + 1, *level % variants(s), single) &&
          !(*map_put(&s->tried, single_key(*single)))++) return true;
  return false;
}

// Most faults are in the user's own code, but a loop there must not crowd out all other places.
static enum rank rank_in_turn(uint64_t turn) { return turn % 8 < 6 ? OWN_POINT : turn % 8 == 6 ? OPEN_POINT : OTHER_POINT; }

static bool next_single(search_t *s, single_t *single) {
  if (s->tried.used == s->singles) return false;
  if (next_of_rank(s, rank_in_turn(s->tried.used), single)) return true;
  for (enum rank rank = 0; rank < RANKS; rank++)
    if (next_of_rank(s, rank, single)) return true;
  return false;
}

// ---- making schedules ----

typedef struct {
  enum { TRY_FIRST, TRY_SINGLE, TRY_RANDOM, TRY_VARIATION } kind;
  uint64_t number;
  single_t single;
  uint32_t kept;
  uint32_t aim;           // index of a pair, or NOBODY
} trial_t;

// Draws one of the times at which a thread met a point: half by place and half by time, since
// what happens only once would otherwise drown in the loops around it. Where a lock guards the
// memory, a switch at the lock does as well.
static uint32_t draw_point(const search_t *s, const uint16_t *hits, uint32_t points, uint64_t *state) {
  const point_t *point = s->b->points.list;
  uint64_t by_place = draw(state, 2);
  for (enum rank rank = rank_in_turn(draw(state, 8)); rank < RANKS; rank++) {
    uint64_t sum = 0;
    for (uint32_t i = 0; i < points; i++)
      if (point[i].rank <= rank) sum += by_place ? hits[i] != 0 : hits[i];
    for (uint64_t i = 0, at = sum ? draw(state, sum) : 0; sum; i++) {
      uint64_t weight = point[i].rank > rank ? 0 : by_place ? hits[i] != 0 : hits[i];
      if (at < weight) return (uint32_t)i;
      at -= weight;
    }
  }
  return (uint32_t)draw(state, points);
}

static uint64_t draw_hit(uint64_t hits, uint64_t *state) {
  if (draw(state, 2)) hits = draw(state, hits + 1);  // rather an early one
  return 1 + draw(state, hits + 1);                  // it may be met once more in a changed run
}

static uint64_t random_pause(const search_t *s, uint64_t *state) {
  enum { SHORTEST = 10000 };
  uint64_t steps = 1;
  if (s->pauses && draw(state, 2)) return s->pause[draw(state, s->pauses)];
  while (steps < 40 && (uint64_t)SHORTEST << steps <= s->longest_pause) steps++;
  return s->longest_pause < SHORTEST ? 0 : (uint64_t)SHORTEST << draw(state, steps);
}

// Forces switches at a few points. The first one may be aimed: the thread waits before an
// instruction until another thread has passed one that touches the same memory (compare "Race
// Directed Random Testing of Concurrent Programs", Sen, 2008). At some of them time passes.
static void add_alarms(const search_t *s, const hits_t *hits, uint64_t choices, uint32_t aim, plan_t *plan, uint64_t *state) {
  plan->alarms = 1;
  while (plan->alarms < MAX_ALARMS && draw(state, 2)) plan->alarms++;
  for (uint32_t i = 0; i < plan->alarms; i++) {
    plan->alarm[i].until = NO_POINT;
    if (i == 0 && aim != NOBODY) {
      const struct pair *p = &s->pairs[aim];
      plan->alarm[i].point = p->point;
      plan->alarm[i].hit = draw_hit(p->point < hits->points ? hits->contested[p->point] : 0, state);
      plan->alarm[i].until = p->until;
      plan->alarm[i].next = p->next;
      continue;
    }
    if (choices && draw(state, 4) == 0) {
      plan->alarm[i].point = NO_POINT;
      plan->alarm[i].hit = 1 + draw(state, choices);
      continue;
    }
    uint64_t pause = draw(state, s->pauses ? 4 : 16) ? 0 : random_pause(s, state);
    const uint16_t *times = pause ? hits->total : hits->contested;
    uint32_t point = draw_point(s, times, hits->points, state);
    plan->alarm[i].point = point;
    plan->alarm[i].hit = draw_hit(times[point], state);
    plan->alarm[i].delay = pause;
  }
}

static void add_uniform_alarms(const hits_t *hits, plan_t *plan, uint64_t *state) {
  uint64_t sum = 0;
  for (uint32_t i = 0; i < hits->points; i++) sum += hits->contested[i];
  while (sum && plan->alarms < 2) {
    uint64_t at = draw(state, sum);
    uint32_t point = 0;
    while (at >= hits->contested[point]) at -= hits->contested[point++];
    plan->alarm[plan->alarms].point = point;
    plan->alarm[plan->alarms].hit = at + 1;
    plan->alarm[plan->alarms++].until = NO_POINT;
  }
}

// Every thread gets a priority and the highest one runs, except where an alarm puts it behind
// all others ("A Randomized Scheduler with Probabilistic Guarantees of Finding Bugs",
// Burckhardt et al., 2010). Some switch at random instead, most of them at the beginning,
// because many faults need no more than that. A few lines of the user's own need many switches
// close together, which would be hopeless among all the points of the libraries.
static void random_plan(const search_t *s, const hits_t *hits, uint64_t choices, uint32_t aim, plan_t *plan, uint64_t *state) {
  if (s->strategy == SEARCH_RANDOM || (s->strategy == SEARCH_GUIDED && draw(state, s->done < MOSTLY_RANDOM ? 2 : 4) == 0)) {
    bool only_own = s->strategy == SEARCH_GUIDED && draw(state, 4);
    plan->rule = RULE_WALK;
    plan->walk_rank = only_own ? OWN_POINT : OTHER_POINT;
    plan->walk = 1u << (only_own ? draw(state, 5) : 1 + draw(state, 9));
    if (s->strategy == SEARCH_GUIDED && s->pauses && draw(state, 2)) plan->pause = s->pause[draw(state, s->pauses)];
    return;
  }
  plan->rule = RULE_PRIORITY;
  if (s->strategy == SEARCH_GUIDED) add_alarms(s, hits, choices, aim, plan, state);
  else add_uniform_alarms(hits, plan, state);
}

plan_t few_switches(const search_t *s, uint64_t number) {
  uint64_t state = mix(s->seed, UINT64_MAX - number);
  uint32_t aim = s->pair_count && draw(&state, 2) ? (uint32_t)draw(&state, s->pair_count) : NOBODY;
  plan_t plan = {.seed = mix(state, 1) | 1, .rule = RULE_PRIORITY};
  if (s->b->points.count) add_alarms(s, &s->most, s->choices, aim, &plan, &state);
  return plan;
}

static void vary_plan(const search_t *s, const kept_t *kept, uint32_t aim, plan_t *plan, uint64_t *state) {
  static departure_t *some;
  plan->list = kept->list.list;
  plan->count = kept->list.count;
  uint64_t way = draw(state, 8);
  if (way < 2 && kept->choices) {
    plan->handover = 1 + draw(state, kept->choices);
    random_plan(s, &kept->hits, kept->choices, aim, plan, state);
    return;
  }
  if (way == 2 && kept->list.count) {
    uint32_t from = (uint32_t)draw(state, plan->count), without = 1 + (uint32_t)draw(state, plan->count - from);
    some = realloc(some, plan->count * sizeof *some);
    if (!some) abort();
    memcpy(some, plan->list, from * sizeof *some);
    memcpy(some + from, plan->list + from + without, (plan->count - from - without) * sizeof *some);
    plan->list = some;
    plan->count -= without;
  }
  add_alarms(s, &kept->hits, kept->choices, aim, plan, state);
}

static plan_t make_plan(const search_t *s, const trial_t *t) {
  uint64_t state = mix(s->seed, t->number);
  if (t->kind == TRY_SINGLE) return single_plan(t->single);
  plan_t plan = {.seed = mix(state, 1) | 1};
  if (t->kind == TRY_FIRST || !s->b->points.count) plan.rule = RULE_PRIORITY;
  else if (t->kind == TRY_RANDOM) random_plan(s, &s->most, s->choices, t->aim, &plan, &state);
  else vary_plan(s, &s->kept[t->kept], t->aim, &plan, &state);
  return plan;
}

// ---- one generation ----

typedef struct {
  outcome_t outcome;
  uint32_t news_count, code_count, log_count;
  bool is_new, too_long;
  struct {
    uint16_t pair;
    uint8_t count;
  } news[MOST_NEWS];
  uint64_t code[MOST_NEW_CODE], timers[TIMERS];
  departure_t log[MOST_LOGGED];
} report_t;

typedef struct {
  search_t *s;
  trial_t trials[MOST_JOBS];
  report_t *reports;
  uint16_t *total, *contested;  // by job and point
} generation_t;

static void write_report(search_t *s, report_t *r, bool in_full, uint16_t *total, uint16_t *contested) {
  const schedule_t *schedule = &s->b->m->schedule;
  const coverage_t *v = &s->coverage;
  for (uint32_t i = 0; i < COVER_SIZE && r->news_count < MOST_NEWS; i++) {
    uint8_t count = coverage_bucket(v->counts[i]);
    if (!(count & ~s->seen[i])) continue;
    r->news[r->news_count].pair = (uint16_t)i;
    r->news[r->news_count++].count = count;
  }
  for (uint32_t i = 0; i < v->code_count; i++) r->code[r->code_count++] = v->code[i].key;
  memcpy(r->timers, schedule->timers, sizeof r->timers);
  r->is_new = r->news_count || r->code_count;
  r->too_long = schedule->log_count > MOST_LOGGED;
  if (r->too_long || !(r->is_new || in_full)) return;
  r->log_count = schedule->log_count;
  if (r->log_count) memcpy(r->log, schedule->log, r->log_count * sizeof *r->log);
  for (uint32_t i = 0; i < s->b->points.count; i++) {
    total[i] = clip(schedule->totals[i]);
    contested[i] = clip(schedule->contested[i]);
  }
}

static bool try_schedule(box_t *b, void *context, uint64_t job) {
  generation_t *g = context;
  search_t *s = g->s;
  report_t *r = &g->reports[job];
  plan_t plan = make_plan(s, &g->trials[job]);
  coverage_begin(&s->coverage);
  b->m->schedule.record = true;
  r->outcome = box_run(b, &plan);
  b->m->schedule.record = false;
  write_report(s, r, g->trials[job].kind == TRY_FIRST, &g->total[job * b->points.count], &g->contested[job * b->points.count]);
  coverage_end(&s->coverage, &b->m->cpu);
  return outcome_fails(&r->outcome);
}

// Takes what this run has seen for the first time. Returns whether there was anything left:
// other runs of the generation may have seen the same.
static bool learn(search_t *s, const report_t *r, bool *new_code) {
  bool anything = false;
  for (uint32_t i = 0; i < r->news_count; i++) {
    uint8_t *seen = &s->seen[r->news[i].pair];
    if (!(r->news[i].count & ~*seen)) continue;
    *seen |= r->news[i].count;
    anything = true;
  }
  *new_code = false;
  for (uint32_t i = 0; i < r->code_count; i++) *new_code |= !(*map_put(&s->code, r->code[i]))++;
  return anything || *new_code;
}

static kept_t *keep(search_t *s, const outcome_t *o, const departure_t *list, uint32_t count, const uint16_t *total, const uint16_t *contested) {
  uint32_t points = s->b->points.count;
  if (s->kept_count == s->kept_cap) {
    s->kept_cap = s->kept_cap ? s->kept_cap * 2 : 256;
    s->kept = realloc(s->kept, s->kept_cap * sizeof *s->kept);
    if (!s->kept) abort();
  }
  kept_t *k = &s->kept[s->kept_count++];
  *k = (kept_t){.choices = o->choices, .instructions = o->instructions - s->b->skipped};
  k->list = (departures_t){malloc(count * sizeof *list + 1), count};
  if (!k->list.list) abort();
  if (count) memcpy(k->list.list, list, count * sizeof *list);
  hits_resize(&k->hits, points);
  if (points) memcpy(k->hits.total, total, points * sizeof *total), memcpy(k->hits.contested, contested, points * sizeof *contested);
  hits_raise(&s->most, total, contested);
  return k;
}

static void count_run(search_t *s, const outcome_t *o) {
  s->instructions += o->instructions - s->b->skipped;
  if (!(*map_put(&s->paths, o->path))++) s->different++;
}

// Runs that led to new code may have met new points. Those come first, then all the others,
// as long as this takes less than a third of the time.
static void profile_kept(search_t *s) {
  plan_t plans[64];
  uint32_t count = 0;
  for (int pass = 0; pass < 2; pass++) {
    for (uint32_t i = s->profiled; i < s->kept_count && count < 64; i++) {
      kept_t *k = &s->kept[i];
      if (k->profiled || (pass == 0 && !k->new_code)) continue;
      if (i >= FIRST_ONES && s->profile_cost > s->instructions / 2) break;
      s->profile_cost += 2 * TRACE_COST * k->instructions;
      k->profiled = true;
      plans[count++] = (plan_t){.list = k->list.list, .count = k->list.count};
    }
  }
  while (s->profiled < s->kept_count && s->kept[s->profiled].profiled) s->profiled++;
  if (count) profile(s, plans, count);
}

// The least tried of three kept ones.
static uint32_t pick_kept(search_t *s, uint64_t *state) {
  uint32_t best = (uint32_t)draw(state, s->kept_count);
  for (int i = 0; i < 2; i++) {
    uint32_t other = (uint32_t)draw(state, s->kept_count);
    if (s->kept[other].picks < s->kept[best].picks) best = other;
  }
  s->kept[best].picks++;
  return best;
}

// Half of the time the least tried of a few pairs that have not met yet, or else any pair.
static uint32_t pick_aim(search_t *s, const hits_t *hits, uint64_t *state) {
  uint32_t best = NOBODY;
  if (!s->pair_count || draw(state, 2)) return NOBODY;
  for (int i = 0; i < 64; i++) {
    bool any = !s->unseen_count || i >= 48;
    uint32_t unseen = i % 2 && s->unseen_own ? s->unseen_own : s->unseen_count;
    uint32_t other = any ? (uint32_t)draw(state, s->pair_count) : s->unseen[draw(state, unseen)];
    const struct pair *p = &s->pairs[other];
    if (p->point >= hits->points || !hits->contested[p->point]) continue;
    if (best == NOBODY || p->tries < s->pairs[best].tries) best = other;
    if (any) break;
  }
  if (best != NOBODY) s->pairs[best].tries++;
  return best;
}

static uint64_t fill_generation(search_t *s, generation_t *g, uint64_t most) {
  uint64_t each = s->instructions / s->done + 1, size = WORK / each;
  if (size > s->done + 63) size = s->done + 63;
  if (size < 64) size = 64;
  if (size > MOST_JOBS) size = MOST_JOBS;
  if (s->done < FIRST_ONES) size = FIRST_ONES - s->done;
  if (size > most) size = most;
  list_unseen(s);
  for (uint64_t i = 0; i < size; i++) {
    trial_t *t = &g->trials[i];
    uint64_t number = s->done + i, state = mix(~s->seed, number);
    *t = (trial_t){.kind = TRY_RANDOM, .number = number, .aim = NOBODY};
    if (number < FIRST_ONES) t->kind = TRY_FIRST;
    if (number < FIRST_ONES || s->strategy != SEARCH_GUIDED) continue;
    if (number % (number < MOSTLY_SINGLE ? 2 : 4) == 1 && next_single(s, &t->single)) {
      t->kind = TRY_SINGLE;
      continue;
    }
    if (number % 4 == 2 || (number % 4 != 3 && number > MOSTLY_RANDOM)) t->kind = TRY_VARIATION, t->kept = pick_kept(s, &state);
    t->aim = pick_aim(s, t->kind == TRY_VARIATION ? &s->kept[t->kept].hits : &s->most, &state);
  }
  return size;
}

static bool run_generation(search_t *s, uint64_t most, failure_t *failure) {
  static generation_t g;
  uint32_t points = s->b->points.count;
  uint64_t count = fill_generation(s, &g, most), hits_size = count * points * sizeof *g.total + 1;
  g.s = s;
  g.reports = shared_memory(count * sizeof *g.reports);
  g.total = shared_memory(hits_size);
  g.contested = shared_memory(hits_size);
  uint64_t found = box_run_jobs(s->b, count, try_schedule, &g);
  if (found < count) {
    plan_t plan = make_plan(s, &g.trials[found]);
    failure->number = g.trials[found].number;
    failure->departures = box_record(s->b, &plan, &failure->outcome);
  }
  for (uint64_t i = 0; i < count && i <= found; i++) {
    const report_t *r = &g.reports[i];
    bool new_code, is_first = g.trials[i].kind == TRY_FIRST;
    count_run(s, &r->outcome);
    if (s->strategy == SEARCH_GUIDED) learn_timers(s, r->timers);
    if (!is_first && (s->strategy != SEARCH_GUIDED || !r->is_new)) continue;
    if ((!learn(s, r, &new_code) && !is_first) || r->too_long) continue;
    keep(s, &r->outcome, r->log, r->log_count, &g.total[i * points], &g.contested[i * points])->new_code = new_code;
  }
  s->done += found < count ? found + 1 : count;
  munmap(g.reports, count * sizeof *g.reports);
  munmap(g.total, hits_size);
  munmap(g.contested, hits_size);
  return found < count;
}

// ---- the search ----

void search_init(search_t *s, box_t *b, enum strategy strategy, uint64_t longest_pause, uint64_t seed) {
  *s = (search_t){.b = b, .strategy = strategy, .longest_pause = longest_pause, .seed = seed, .seen = calloc(COVER_SIZE, 1)};
  if (!s->seen) abort();
  uint64_t choice = box_first_choice(b);
  files_read(&s->files, b);  // the box can send files only as long as its runs begin at the start
  box_skip_to(b, choice);
  coverage_init(&s->coverage, &s->code);
}

static void learn_all_code(search_t *s) {
  const cpu_t *c = &s->b->m->cpu;
  for (uint64_t pfn = 0; pfn < c->ram_size >> 12; pfn++) {
    const code_page_t *page = c->code[pfn];
    for (uint32_t slot = 0; page && slot < SLOTS; slot++)
      if (page->ops[slot].fn != page->decode) *map_put(&s->code, code_key(page, slot)) = 1;
  }
}

static bool begin(search_t *s, failure_t *failure) {
  outcome_t outcome = box_run(s->b, &(plan_t){0});
  count_run(s, &outcome);
  s->done = 1;
  s->choices = outcome.choices;
  learn_timers(s, s->b->m->schedule.timers);
  if (outcome_fails(&outcome)) {
    if (outcome.reason == STOP_LIMIT) {
      box_set_limits(s->b, 0, 0);
      box_expect_hang(s->b);
    }
    *failure = (failure_t){.outcome = outcome};
    return true;
  }
  box_set_limits(s->b, outcome.instructions, outcome.time);
  box_run(s->b, &(plan_t){0});  // the first run may have forgotten code, while it was watched
  learn_all_code(s);
  s->b->m->schedule.coverage = &s->coverage;
  profile(s, &(plan_t){0}, 1);
  keep(s, &outcome, NULL, 0, s->in_order.total, s->in_order.contested)->profiled = true;
  return false;
}

bool search_step(search_t *s, uint64_t most, failure_t *failure) {
  if (!s->done) return begin(s, failure);
  profile_kept(s);
  return run_generation(s, most, failure);
}
