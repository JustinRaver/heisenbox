#include "watch.h"

#include "syscalls.h"

uint8_t watch_calls(const tracked_t *t, uint64_t *back, uint32_t most) {
  uint32_t n = t->count < most ? t->count : most;
  for (uint32_t i = 0; i < n; i++) back[i] = t->calls[t->count - 1 - i].back;
  return (uint8_t)n;
}

static uint64_t take_order(watch_t *w, machine_t *m) {
  uint64_t order = w->order++;
  moments_t *at = w->moments;
  for (; at && at->next < at->count && at->orders[at->next] <= order; at->next++)
    if (at->orders[at->next] == order) at->reached(at, w, m, at->next);
  return order;
}

static void watch_access(observer_t *o, machine_t *m, const access_t *a) {
  watch_t *w = (watch_t *)o;
  uint32_t thread = shared_thread(&w->shared, m);
  uint32_t granule = thread == NOBODY ? NOBODY : shared_granule(&w->shared, m, a->va);
  if (granule == NOBODY) return;
  if (!w->second) {
    shared_mark(&w->shared, granule, thread, a->kind == ACCESS_WRITE || a->kind == ACCESS_ATOMIC);
    return;
  }
  tracked_t *t = &w->threads[thread];
  t->pc = a->pc;
  t->space = m->cpu.satp;
  t->in_system = false;
  if (!shared_conflicts(&w->shared, granule) && !(w->also && map_get(w->also, a->pc))) return;
  uint32_t nth = ++*map_put(&w->executed, mix(m->schedule.threads[thread].name, a->pc));
  entry_t *e = &w->entries[w->entry_count++ % MOST_ENTRIES];
  *e = (entry_t){.thread = thread, .granule = granule, .nth = nth, .access = *a};
  e->depth = watch_calls(t, e->back, NEAR_FRAMES);
  e->by_allocator = t->allocating;
  e->order = take_order(w, m);
}

static void read_path(machine_t *m, system_t *s) {
  int path = syscall_info(s->number).path;
  for (size_t i = 0; path >= 0 && i < sizeof s->path - 1; i++)
    if (!cpu_peek(&m->cpu, m->cpu.satp, s->arg[path] + i, &s->path[i], 1) || !s->path[i]) break;
}

static void watch_syscall(observer_t *o, machine_t *m, uint64_t pc) {
  watch_t *w = (watch_t *)o;
  uint32_t thread = shared_thread(&w->shared, m);
  shared_forget(&w->shared);
  if (thread == NOBODY) return;
  tracked_t *t = &w->threads[thread];
  t->pc = pc;
  t->space = m->cpu.satp;
  t->in_system = true;
  if (!w->second) return;
  system_t *s = &w->systems[w->system_count % MOST_SYSTEMS];
  t->calling = ++w->system_count;
  *s = (system_t){.order = take_order(w, m), .pc = pc, .number = m->cpu.x[17], .thread = thread};
  memcpy(s->arg, &m->cpu.x[10], sizeof s->arg);
  s->depth = watch_calls(t, s->back, NEAR_FRAMES);
  read_path(m, s);
}

static void watch_resumed(observer_t *o, machine_t *m) {
  watch_t *w = (watch_t *)o;
  uint32_t thread = shared_thread(&w->shared, m);
  if (thread == NOBODY || !w->second) return;
  tracked_t *t = &w->threads[thread];
  t->space = m->cpu.satp;
  t->resumed = w->order;
  if (!t->calling) return;
  uint64_t at = t->calling - 1;
  t->calling = 0;
  if (at + MOST_SYSTEMS < w->system_count) return;
  system_t *s = &w->systems[at % MOST_SYSTEMS];
  s->result = m->cpu.x[10];
  s->returned = true;
  if (s->waited) s->returned_at = take_order(w, m);
  if (!s->path[0]) read_path(m, s);  // the page may have been absent before the kernel read it
}

static enum allocator allocator_at(watch_t *w, machine_t *m, uint32_t thread, uint64_t target) {
  uint64_t program = mix((uint32_t)m->schedule.threads[thread].process, m->mapping_count);
  uint32_t *known = map_put(&w->functions, mix(program, target));
  if (!*known) {
    names_t now = {.files = w->files, .mappings = m->mappings, .mapping_count = m->mapping_count,
                   .threads = m->schedule.threads, .thread_count = m->schedule.thread_count};
    frame_t f = name_code(&now, thread, target);
    *known = (uint32_t)allocator_named(f.function) + 1;
    free_frame(&f);
  }
  return (enum allocator)(*known - 1);
}

// The thread has just called the function at `target`.
static void note_allocator(watch_t *w, machine_t *m, uint32_t thread, uint64_t target) {
  tracked_t *t = &w->threads[thread];
  if (!w->files || t->allocating) return;
  enum allocator kind = allocator_at(w, m, thread, target);
  if (kind == NO_ALLOCATOR) return;
  const uint64_t *a = &m->cpu.x[10];
  t->allocating = t->count;
  t->allocation = (allocation_t){.kind = kind, .arg = {a[0], a[1], a[2]}, .at.pc = target};
  t->allocation.at.depth = watch_calls(t, t->allocation.at.back, NEAR_FRAMES);
  heap_call(&w->heap, &t->allocation, m->schedule.threads[thread].process, thread, take_order(w, m));
}

static void watch_call(observer_t *o, machine_t *m, uint64_t target, uint64_t back) {
  watch_t *w = (watch_t *)o;
  uint32_t thread = shared_thread(&w->shared, m);
  if (thread == NOBODY || !w->second) return;
  tracked_t *t = &w->threads[thread];
  uint64_t sp = m->cpu.x[2];
  t->pc = target;
  t->space = m->cpu.satp;
  t->in_system = false;
  if (!t->stack_high || sp > t->stack_high || t->stack_high - sp > 1u << 30) t->stack_high = t->stack_low = sp;
  if (sp < t->stack_low) t->stack_low = sp;
  if (back == target) {
    note_allocator(w, m, thread, target);
    return;
  }
  if (back) {
    while (t->count && t->calls[t->count - 1].sp < sp) t->count--;  // left behind by longjmp or an exception
    if (t->count < t->allocating) t->allocating = 0;
    if (t->count == t->cap) {
      t->cap = t->cap ? t->cap * 2 : 32;
      t->calls = realloc(t->calls, t->cap * sizeof *t->calls);
      if (!t->calls) abort();
    }
    uint64_t *seen = &t->outer_seen[mix(0, target) % 64];
    if (t->count < OUTER_DEPTH && t->outer_count < OUTER_CALLS && *seen != target) {
      *seen = target;
      t->outer[t->outer_count].target = target;
      t->outer[t->outer_count++].depth = t->count;
    }
    t->calls[t->count++] = (call_t){back, sp};
    note_allocator(w, m, thread, target);
    return;
  }
  for (uint32_t i = t->count; i-- > 0;) {
    if (t->calls[i].back != target) continue;
    t->count = i;
    break;
  }
  if (t->count >= t->allocating) return;
  t->allocating = 0;
  heap_return(&w->heap, m, &t->allocation, m->cpu.x[10], m->schedule.threads[thread].process, thread, take_order(w, m));
}

static void watch_choice(observer_t *o, machine_t *m, const choice_t *choice) {
  watch_t *w = (watch_t *)o;
  shared_forget(&w->shared);
  if (!w->second) return;
  const schedule_t *s = &m->schedule;
  cpu_read_physical(&m->cpu, s->threads[choice->to].comm, w->threads[choice->to].comm, 16);
  uint64_t calling = w->threads[choice->from].calling;
  if (choice->why == WHY_BLOCK && calling && calling + MOST_SYSTEMS > w->system_count) w->systems[(calling - 1) % MOST_SYSTEMS].waited = true;
  if (choice->to == choice->from && choice->why != WHY_POINT) return;
  if (w->change_count == w->change_cap) {
    w->change_cap = w->change_cap ? w->change_cap * 2 : 256;
    w->changes = realloc(w->changes, w->change_cap * sizeof *w->changes);
    if (!w->changes) abort();
  }
  uint32_t loser = choice->why == WHY_BLOCK ? choice->dull : choice->from;
  tracked_t *t = &w->threads[loser];
  change_t *c = &w->changes[w->change_count++];
  *c = (change_t){.order = take_order(w, m), .choice = *choice, .delay = s->delay};
  c->pc = choice->why == WHY_POINT ? s->threads[loser].resume_at : t->pc;
  c->depth = watch_calls(t, c->back, MAX_FRAMES);
}

void watch_free(watch_t *w) {
  for (uint32_t i = 0; i < MAX_THREADS; i++) free(w->threads[i].calls);
  free(w->threads), free(w->entries), free(w->changes), free(w->systems), free(w->executed.entries);
  free(w->functions.entries), heap_free(&w->heap);
  shared_free(&w->shared);
}

// One run under observation. The first one only finds the memory that threads share.
static outcome_t observe(box_t *b, const departures_t *d, watch_t *w, bool second) {
  machine_t *m = b->m;
  w->second = second;
  shared_forget(&w->shared);
  cpu_flush_code(&m->cpu);
  m->observer = &w->observer;
  outcome_t outcome = box_run(b, &(plan_t){.list = d->list, .count = d->count});
  m->observer = NULL;
  cpu_flush_code(&m->cpu);
  return outcome;
}

outcome_t watch(box_t *b, const departures_t *d, watch_t *w) {
  w->observer = (observer_t){.access = watch_access, .syscall = watch_syscall, .resumed = watch_resumed,
                             .call = watch_call, .choice = watch_choice};
  w->threads = calloc(MAX_THREADS, sizeof *w->threads);
  w->entries = malloc(MOST_ENTRIES * sizeof *w->entries);
  w->systems = malloc(MOST_SYSTEMS * sizeof *w->systems);
  if (!w->threads || !w->entries || !w->systems) abort();
  shared_init(&w->shared, b->m);
  observe(b, d, w, false);
  return observe(b, d, w, true);
}

// The shared memory and the kinds of functions stay, so that everything gets the same position as before,
// whatever has become known about the programs since then.
void watch_again(box_t *b, const departures_t *d, watch_t *w, moments_t *moments) {
  for (uint32_t i = 0; i < MAX_THREADS; i++) free(w->threads[i].calls);
  memset(w->threads, 0, MAX_THREADS * sizeof *w->threads);
  heap_free(&w->heap), free(w->executed.entries);
  w->heap = (heap_t){0};
  w->executed = (map_t){0};
  w->order = w->entry_count = w->system_count = w->change_count = 0;
  w->moments = moments;
  observe(b, d, w, true);
  w->moments = NULL;
}
