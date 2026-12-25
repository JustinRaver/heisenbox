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

// To be called for every departure from the default order. The last one is what matters if the program hangs.
static void note_departure(watch_t *w, const schedule_t *s) {
  if (s->departed_at == w->departed_at) return;
  w->departed_at = s->departed_at;
  w->entries_then = w->entry_count;
  w->systems_then = w->system_count;
}

static bool is_full(watch_t *w) {
  bool goes_on_for_ever = w->hangs && w->departed_at == w->last_departure;
  w->full |= goes_on_for_ever && (w->entry_count - w->entries_then > MOST_ENTRIES / 4 * 3 || w->system_count - w->systems_then > MOST_SYSTEMS / 4 * 3);
  return w->full;
}

static void is_at(tracked_t *t, const machine_t *m, uint64_t pc) {
  t->pc = pc;
  t->age = m->mapping_count;
  t->space = m->cpu.satp;
}

// ---- memory ----

static uint32_t block_at(const watch_t *w, const machine_t *m, uint32_t thread, uint64_t va) {
  return heap_at(&w->heap, m->schedule.threads[thread].process, va);
}

uint64_t watch_place(const watch_t *w, uint32_t block, uint64_t va) {
  return block == NO_BLOCK ? va : mix(w->heap.blocks[block].identity, va - w->heap.blocks[block].start);
}

// The kernel copies in small pieces. Those that belong together become one entry.
static bool continues_last(watch_t *w, uint32_t thread, uint32_t granule, const access_t *a) {
  entry_t *e = w->entry_count ? &w->entries[(w->entry_count - 1) % MOST_ENTRIES] : NULL;
  if (!e || !a->by_kernel || !e->access.by_kernel || e->order != w->order - 1 || e->thread != thread || e->granule != granule) return false;
  if (e->access.kind != a->kind || e->access.va + e->access.size != a->va || e->access.size + a->size > 8) return false;
  e->access.value |= a->value << 8 * e->access.size;
  e->access.old |= a->old << 8 * e->access.size;
  e->access.size += a->size;
  return true;
}

static void write_down(watch_t *w, machine_t *m, uint32_t thread, uint32_t granule, const access_t *a) {
  tracked_t *t = &w->threads[thread];
  if (is_full(w) || continues_last(w, thread, granule, a)) return;
  uint32_t block = block_at(w, m, thread, a->va);
  uint64_t key = mix(mix(m->schedule.threads[thread].name, t->pc), watch_place(w, block, a->va));
  entry_t *e = &w->entries[w->entry_count++ % MOST_ENTRIES];
  *e = (entry_t){.thread = thread, .granule = granule, .nth = ++*map_put(&w->executed, key), .block = block,
                 .target = NO_BLOCK, .old_target = NO_BLOCK, .age = t->age, .access = *a, .system = a->by_kernel ? t->system : 0};
  e->access.pc = t->pc;
  if (a->size == 8) e->target = block_at(w, m, thread, a->value);
  if (a->size == 8) e->old_target = a->old == a->value ? e->target : block_at(w, m, thread, a->old);
  e->depth = watch_calls(t, e->back, NEAR_FRAMES);
  e->by_allocator = t->allocating;
  e->order = take_order(w, m);
}

static void watch_access(observer_t *o, machine_t *m, const access_t *a) {
  watch_t *w = (watch_t *)o;
  uint32_t thread = shared_thread(&w->shared, m);
  if (thread == NOBODY || (a->by_kernel && !w->threads[thread].moves_data)) return;
  if (w->second && !w->moments && !a->by_kernel && a->kind == ACCESS_WRITE) python_stored(&w->python, m, w->files, thread, a, w->order);
  uint32_t granule = shared_granule(&w->shared, m, a->va);
  if (granule == NOBODY) return;
  if (!w->second) {
    shared_mark(&w->shared, granule, thread, a->kind == ACCESS_WRITE || a->kind == ACCESS_ATOMIC);
    return;
  }
  if (!a->by_kernel) is_at(&w->threads[thread], m, a->pc);
  if (shared_conflicts(&w->shared, granule) || (w->also && !a->by_kernel && map_get(w->also, a->pc))) write_down(w, m, thread, granule, a);
}

static void watch_fault(observer_t *o, machine_t *m) {
  watch_t *w = (watch_t *)o;
  const cpu_t *c = &m->cpu;
  uint32_t thread = shared_thread(&w->shared, m);
  bool is_jump = c->trap_cause == CAUSE_FETCH_PAGE || c->trap_cause == CAUSE_FETCH_ACCESS;
  bool is_write = c->trap_cause == CAUSE_STORE_PAGE || c->trap_cause == CAUSE_STORE_ACCESS;
  if (thread == NOBODY || !w->second || !(is_jump || is_write || c->trap_cause == CAUSE_LOAD_PAGE || c->trap_cause == CAUSE_LOAD_ACCESS)) return;
  tracked_t *t = &w->threads[thread];
  uint64_t pa;
  is_at(t, m, c->pc);
  t->fault.pc = c->pc;
  t->fault.va = c->trap_value;
  t->fault.sp = c->x[2];
  t->fault.order = w->order;
  t->fault.block = block_at(w, m, thread, c->trap_value);
  t->fault.kind = is_write ? ACCESS_WRITE : ACCESS_READ;
  t->fault.is_jump = is_jump;
  t->fault.mapped = cpu_translate_quiet(&m->cpu, c->satp, c->trap_value, &pa);
}

// ---- the kernel ----

static void read_path(machine_t *m, system_t *s) {
  int path = syscall_info(s->number).path;
  for (size_t i = 0; path >= 0 && i < sizeof s->path - 1; i++)
    if (!cpu_peek(&m->cpu, m->cpu.satp, s->arg[path] + i, &s->path[i], 1) || !s->path[i]) break;
}

static void watch_syscall(observer_t *o, machine_t *m, uint64_t pc) {
  watch_t *w = (watch_t *)o;
  uint32_t thread = shared_thread(&w->shared, m);
  if (thread == NOBODY) return;
  tracked_t *t = &w->threads[thread];
  is_at(t, m, pc);
  t->in_system = true;
  t->moves_data = syscall_moves_data(m->cpu.x[17]);
  t->system = (uint16_t)m->cpu.x[17];
  if (!w->second || is_full(w)) return;
  system_t *s = &w->systems[w->system_count % MOST_SYSTEMS];
  t->calling = ++w->system_count;
  *s = (system_t){.order = take_order(w, m), .pc = pc, .number = m->cpu.x[17], .thread = thread, .age = t->age};
  memcpy(s->arg, &m->cpu.x[10], sizeof s->arg);
  s->depth = watch_calls(t, s->back, NEAR_FRAMES);
  read_path(m, s);
}

static void watch_resumed(observer_t *o, machine_t *m) {
  watch_t *w = (watch_t *)o;
  uint32_t thread = shared_thread(&w->shared, m);
  uint64_t from, to;
  shared_forget(&w->shared);
  if (thread == NOBODY) return;
  tracked_t *t = &w->threads[thread];
  t->in_system = t->moves_data = false;
  if (!w->second) return;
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
  if (syscall_replaces_memory(s->number, s->arg, s->result, &from, &to)) heap_forget(&w->heap, m->schedule.threads[thread].process, from, to - from);
}

static void watch_event(observer_t *o, machine_t *m, const uint64_t *arg) {
  watch_t *w = (watch_t *)o;
  shared_event(&w->shared, m, arg);
  const thread_t *who = arg[0] == EVENT_FORK || arg[0] == EVENT_EXEC || arg[0] == EVENT_EXIT ? schedule_find(&m->schedule, arg[1]) : NULL;
  if (!who || !w->second) return;
  tracked_t *t = &w->threads[who - m->schedule.threads];
  if (arg[0] == EVENT_FORK) t->born = w->order;
  if (arg[0] == EVENT_EXIT) {
    t->has_ended = true;
    t->ended = w->order;
    if (arg[3] && !t->in_system) t->pc = arg[3], t->age = m->mapping_count;
  }
  if (arg[0] != EVENT_EXEC) return;
  t->count = t->outer_count = t->allocating = 0;
  memset(t->outer_seen, 0, sizeof t->outer_seen);
  t->stack_low = t->stack_high = 0;
  heap_forget_all(&w->heap, who->process);
  python_forget(&w->python, (uint32_t)(who - m->schedule.threads));
}

static void watch_choice(observer_t *o, machine_t *m, const choice_t *choice) {
  watch_t *w = (watch_t *)o;
  shared_forget(&w->shared);
  if (!w->second) return;
  const schedule_t *s = &m->schedule;
  cpu_read_physical(&m->cpu, s->threads[choice->to].comm, w->threads[choice->to].comm, 16);
  uint64_t calling = w->threads[choice->from].calling;
  if (choice->why == WHY_BLOCK && calling && calling + MOST_SYSTEMS > w->system_count) w->systems[(calling - 1) % MOST_SYSTEMS].waited = true;
  note_departure(w, s);
  if (is_full(w) || (choice->to == choice->from && choice->why != WHY_POINT)) return;
  if (w->change_count == w->change_cap) {
    w->change_cap = w->change_cap ? w->change_cap * 2 : 256;
    w->changes = realloc(w->changes, w->change_cap * sizeof *w->changes);
    if (!w->changes) abort();
  }
  uint32_t loser = choice->dull;
  tracked_t *t = &w->threads[loser];
  change_t *c = &w->changes[w->change_count++];
  *c = (change_t){.order = take_order(w, m), .choice = *choice, .delay = s->delay, .age = t->age};
  c->passes_over = choice->next != loser && choice->next != choice->to && !w->threads[choice->next].pc;
  c->pc = choice->why == WHY_POINT ? s->threads[loser].resume_at : t->pc;  // the next instruction, not the last one
  c->depth = watch_calls(t, c->back, MAX_FRAMES);
}

// ---- calls ----

// What kind of allocator the function at this address is. For a caller only whether it belongs to the inside of one.
static uint32_t allocator_at(watch_t *w, machine_t *m, uint32_t thread, uint64_t pc, bool is_caller) {
  uint64_t program = mix((uint32_t)m->schedule.threads[thread].process, m->mapping_count);
  uint32_t *known = map_put(&w->functions, mix(mix(program, pc), is_caller));
  if (!*known) {
    names_t now = {.files = w->files, .mappings = m->mappings, .mapping_count = m->mapping_count,
                   .threads = m->schedule.threads, .thread_count = m->schedule.thread_count};
    frame_t f = name_code(&now, thread, m->mapping_count, pc);
    *known = 1 + (is_caller ? (uint32_t)(f.source != OWN_SOURCE && allocator_part(f.function)) : (uint32_t)allocator_named(f.function));
    free_frame(&f);
  }
  return *known - 1;
}

// The thread has just called the function at `target`. An allocator also calls itself, for example when a thread ends.
static void note_allocator(watch_t *w, machine_t *m, uint32_t thread, uint64_t target) {
  tracked_t *t = &w->threads[thread];
  if (t->allocating) return;
  enum allocator kind = (enum allocator)allocator_at(w, m, thread, target, false);
  if (kind == NO_ALLOCATOR || (t->count && allocator_at(w, m, thread, t->calls[t->count - 1].back - 1, true))) return;
  const uint64_t *a = &m->cpu.x[10];
  t->allocating = t->count;
  t->allocating_since = w->entry_count;
  t->allocation = (allocation_t){.kind = kind, .arg = {a[0], a[1], a[2]}, .at = {.pc = target, .age = t->age}};
  t->allocation.at.depth = watch_calls(t, t->allocation.at.back, NEAR_FRAMES);
  heap_call(&w->heap, &t->allocation, m->schedule.threads[thread].process, thread, take_order(w, m));
}

// calloc and realloc fill the block before they return it.
static void adopt(watch_t *w, uint32_t thread, uint32_t block) {
  const block_t *b = &w->heap.blocks[block];
  for (uint64_t i = w->entry_count; i > first_entry(w) && i > w->threads[thread].allocating_since;) {
    entry_t *e = &w->entries[--i % MOST_ENTRIES];
    if (e->thread == thread && e->access.va >= b->start && e->access.va - b->start < b->size) e->block = block;
  }
}

// A thread can have several stacks one after another, for signals or coroutines. This follows the present one.
static void follow_stack(tracked_t *t, uint64_t sp) {
  enum { LARGEST_FRAME = 1 << 18 };
  if (sp + LARGEST_FRAME < t->stack_low || sp > t->stack_high + LARGEST_FRAME) t->stack_low = t->stack_high = sp;
  if (sp < t->stack_low) t->stack_low = sp;
  if (sp > t->stack_high) t->stack_high = sp;
}

static void watch_call(observer_t *o, machine_t *m, uint64_t target, uint64_t back) {
  watch_t *w = (watch_t *)o;
  uint32_t thread = shared_thread(&w->shared, m);
  if (thread == NOBODY || !w->second) return;
  tracked_t *t = &w->threads[thread];
  uint64_t sp = m->cpu.x[2];
  is_at(t, m, target);
  follow_stack(t, sp);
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
      t->outer[t->outer_count].order = w->order;
      t->outer[t->outer_count].age = t->age;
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
  const thread_t *self = &m->schedule.threads[thread];
  uint32_t block = heap_return(&w->heap, m, &t->allocation, m->cpu.x[10], self->process, thread, self->name, take_order(w, m));
  if (block != NO_BLOCK) adopt(w, thread, block);
}

// ---- running ----

static void free_threads(watch_t *w) {
  for (uint32_t i = 0; w->threads && i < MAX_THREADS; i++) free(w->threads[i].calls);
  free(w->threads);
  w->threads = NULL;
}

void watch_free(watch_t *w) {
  free_threads(w);
  free(w->entries), free(w->changes), free(w->systems), free(w->executed.entries);
  free(w->functions.entries), heap_free(&w->heap);
  python_trace_free(&w->python);
  shared_free(&w->shared);
}

// One pass. The first one only finds the memory that threads share.
static outcome_t observe(box_t *b, const departures_t *d, watch_t *w, bool second) {
  machine_t *m = b->m;
  free_threads(w);
  w->threads = calloc(MAX_THREADS, sizeof *w->threads);
  if (!w->threads) abort();
  w->second = second;
  shared_begin(&w->shared, second);
  cpu_flush_code(&m->cpu);
  m->observer = &w->observer;
  outcome_t outcome = box_run(b, &(plan_t){.list = d->list, .count = d->count});
  m->observer = NULL;
  cpu_flush_code(&m->cpu);
  return outcome;
}

outcome_t watch(box_t *b, const departures_t *d, watch_t *w) {
  w->observer = (observer_t){.access = watch_access, .fault = watch_fault, .syscall = watch_syscall, .resumed = watch_resumed,
                             .call = watch_call, .choice = watch_choice, .event = watch_event};
  w->entries = malloc(MOST_ENTRIES * sizeof *w->entries);
  w->systems = malloc(MOST_SYSTEMS * sizeof *w->systems);
  if (!w->entries || !w->systems) abort();
  shared_init(&w->shared, b->m);
  heap_init(&w->heap);
  observe(b, d, w, false);
  files_read(w->files, b);
  python_trace_begin(&w->python, w->files);
  return observe(b, d, w, true);
}

// The shared memory and the kinds of functions stay, so that everything gets the same order as before,
// whatever has become known about the programs since then.
void watch_again(box_t *b, const departures_t *d, watch_t *w, moments_t *moments) {
  heap_free(&w->heap), free(w->executed.entries);
  heap_init(&w->heap);
  w->executed = (map_t){0};
  w->order = w->entry_count = w->system_count = w->change_count = 0;
  w->departed_at = w->entries_then = w->systems_then = 0;
  w->full = false;
  w->moments = moments;
  observe(b, d, w, true);
  w->moments = NULL;
}
