#include "explain.h"

#include <signal.h>
#include <stdlib.h>
#include <string.h>

#include "shared.h"
#include "syscalls.h"

// ---- what is written down while the program runs ----

typedef struct {
  uint64_t back, sp;
} call_t;

#define NEAR_FRAMES 8
#define OUTER_CALLS 256
#define OUTER_DEPTH 6

typedef struct {
  call_t *calls;
  uint32_t count, cap;
  uint64_t pc;             // where it was seen last
  bool in_system;
  char comm[17];
  struct {
    uint64_t target;
    uint32_t depth;
  } outer[OUTER_CALLS];    // the functions it called close to the start of its stack
  uint32_t outer_count;
  uint64_t outer_seen[64];
  uint64_t calling;        // number of its system call in the list, plus one, while it lasts
  uint64_t resumed;        // when it last came back from the kernel
} tracked_t;

typedef struct {
  uint64_t order;          // position among everything that was written down
  uint32_t thread, granule;
  uint32_t nth;            // how often the thread has executed this instruction by now
  access_t access;
  uint64_t back[NEAR_FRAMES];  // the innermost calls at that time
  uint8_t depth;
} entry_t;

typedef struct {
  uint64_t order;
  choice_t choice;
  uint64_t pc;             // where the thread that lost the processor stood
  uint64_t delay;
  uint64_t back[MAX_FRAMES];
  uint8_t depth;
} change_t;

typedef struct {
  uint64_t order, pc, number, arg[6], result;
  uint32_t thread;
  bool returned;
  char path[80];
  uint64_t back[NEAR_FRAMES];
  uint8_t depth;
} system_t;

typedef struct {
  observer_t observer;
  shared_t shared;
  bool second;
  const map_t *also;       // instructions to write down even if their memory is not shared
  tracked_t *threads;
  uint64_t order;
  entry_t *entries;        // a ring: only the last ones are kept
  uint64_t entry_count;
  change_t *changes;
  uint32_t change_count, change_cap;
  map_t executed;          // how often, by thread and instruction
  system_t *systems;       // a ring, too
  uint64_t system_count;
} watch_t;

#define MOST_ENTRIES (1u << 17)
#define MOST_SYSTEMS (1u << 14)

static uint8_t near_calls(const tracked_t *t, uint64_t *back, uint32_t most) {
  uint32_t n = t->count < most ? t->count : most;
  for (uint32_t i = 0; i < n; i++) back[i] = t->calls[t->count - 1 - i].back;
  return (uint8_t)n;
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
  t->in_system = false;
  if (!shared_conflicts(&w->shared, granule) && !(w->also && map_get(w->also, a->pc))) return;
  uint32_t nth = ++*map_put(&w->executed, mix(m->schedule.threads[thread].name, a->pc));
  entry_t *e = &w->entries[w->entry_count++ % MOST_ENTRIES];
  *e = (entry_t){.order = w->order++, .thread = thread, .granule = granule, .nth = nth, .access = *a};
  e->depth = near_calls(t, e->back, NEAR_FRAMES);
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
  t->in_system = true;
  if (!w->second) return;
  system_t *s = &w->systems[w->system_count % MOST_SYSTEMS];
  t->calling = ++w->system_count;
  *s = (system_t){.order = w->order++, .pc = pc, .number = m->cpu.x[17], .thread = thread};
  memcpy(s->arg, &m->cpu.x[10], sizeof s->arg);
  s->depth = near_calls(t, s->back, NEAR_FRAMES);
  read_path(m, s);
}

static void watch_resumed(observer_t *o, machine_t *m) {
  watch_t *w = (watch_t *)o;
  uint32_t thread = shared_thread(&w->shared, m);
  if (thread == NOBODY || !w->second) return;
  tracked_t *t = &w->threads[thread];
  t->resumed = w->order;
  if (!t->calling) return;
  uint64_t at = t->calling - 1;
  t->calling = 0;
  if (at + MOST_SYSTEMS < w->system_count) return;
  system_t *s = &w->systems[at % MOST_SYSTEMS];
  s->result = m->cpu.x[10];
  s->returned = true;
  if (!s->path[0]) read_path(m, s);  // the page may have been absent before the kernel read it
}

static void watch_call(observer_t *o, machine_t *m, uint64_t target, uint64_t back) {
  watch_t *w = (watch_t *)o;
  uint32_t thread = shared_thread(&w->shared, m);
  if (thread == NOBODY || !w->second) return;
  tracked_t *t = &w->threads[thread];
  uint64_t sp = m->cpu.x[2];
  t->pc = target;
  t->in_system = false;
  if (back) {
    while (t->count && t->calls[t->count - 1].sp < sp) t->count--;  // left behind by longjmp or an exception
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
    return;
  }
  for (uint32_t i = t->count; i-- > 0;) {
    if (t->calls[i].back != target) continue;
    t->count = i;
    return;
  }
}

static void watch_choice(observer_t *o, machine_t *m, const choice_t *choice) {
  watch_t *w = (watch_t *)o;
  shared_forget(&w->shared);
  if (!w->second) return;
  const schedule_t *s = &m->schedule;
  cpu_read_physical(&m->cpu, s->threads[choice->to].comm, w->threads[choice->to].comm, 16);
  if (choice->to == choice->from && !s->delay) return;
  if (w->change_count == w->change_cap) {
    w->change_cap = w->change_cap ? w->change_cap * 2 : 256;
    w->changes = realloc(w->changes, w->change_cap * sizeof *w->changes);
    if (!w->changes) abort();
  }
  uint32_t loser = choice->why == WHY_BLOCK ? choice->dull : choice->from;
  tracked_t *t = &w->threads[loser];
  change_t *c = &w->changes[w->change_count++];
  *c = (change_t){.order = w->order++, .choice = *choice, .delay = s->delay};
  c->pc = choice->why == WHY_POINT ? s->threads[loser].resume_at : t->pc;
  c->depth = near_calls(t, c->back, MAX_FRAMES);
}

static void watch_free(watch_t *w) {
  for (uint32_t i = 0; i < MAX_THREADS; i++) free(w->threads[i].calls);
  free(w->threads), free(w->entries), free(w->changes), free(w->systems), free(w->executed.entries);
}

static outcome_t watch(box_t *b, const departures_t *d, watch_t *w) {
  machine_t *m = b->m;
  outcome_t outcome = {0};
  w->observer = (observer_t){.access = watch_access, .syscall = watch_syscall, .resumed = watch_resumed,
                             .call = watch_call, .choice = watch_choice};
  w->threads = calloc(MAX_THREADS, sizeof *w->threads);
  w->entries = malloc(MOST_ENTRIES * sizeof *w->entries);
  w->systems = malloc(MOST_SYSTEMS * sizeof *w->systems);
  if (!w->threads || !w->entries || !w->systems) abort();
  shared_init(&w->shared, m);
  for (int pass = 0; pass < 2; pass++) {
    w->second = pass == 1;
    shared_forget(&w->shared);
    machine_restore(m, b->start);
    cpu_flush_code(&m->cpu);
    schedule_follow_list(&m->schedule, d->list, d->count);
    m->observer = &w->observer;
    outcome = box_run(b);
    m->observer = NULL;
  }
  shared_free(&w->shared);
  cpu_flush_code(&m->cpu);
  return outcome;
}

// ---- names ----

typedef struct {
  char *path;
  text_t bytes;
  symbols_t *symbols;
} file_t;

typedef struct {
  machine_t *m;
  file_t *files;
  uint32_t file_count;
  mapping_t *mappings;     // of the observed run: fetching a file starts another one
  uint32_t mapping_count;
  thread_t *threads;
  uint32_t thread_count;
} names_t;

// Lets the agent of the guest send a file, starting from the snapshot.
static void fetch_file(box_t *b, const char *path, text_t *out) {
  machine_t *m = b->m;
  machine_restore(m, b->start);
  schedule_follow_default(&m->schedule);
  m->cpu.x[11] = 1;  // the answer to its question what to do
  m->input = path;
  m->input_len = strlen(path);
  uint64_t limit = b->instruction_limit;
  m->deadline = NEVER;
  if (machine_run(m, m->cpu.icount + limit) == STOP_EXIT && m->exit_code == 0) text_append(out, m->text[TEXT_FILE].data, m->text[TEXT_FILE].len);
  m->input = NULL;
  m->input_len = 0;
}

static void read_files(box_t *b, names_t *n) {
  n->files = calloc(n->m->path_count + 1, sizeof *n->files);
  if (!n->files) abort();
  n->file_count = n->m->path_count;
  for (uint32_t i = 0; i < n->file_count; i++) {
    bool used = false;
    for (uint32_t k = 0; k < n->mapping_count; k++) used |= n->mappings[k].path == i;
    n->files[i].path = n->m->paths[i];
    if (!used) continue;
    fetch_file(b, n->files[i].path, &n->files[i].bytes);
    n->files[i].symbols = symbols_open(n->files[i].bytes.data, n->files[i].bytes.len);
  }
}

// A process that never called exec runs what its parent ran.
static const mapping_t *find_mapping(const names_t *n, uint32_t thread, uint64_t pc) {
  for (uint32_t at = thread; at != NOBODY; at = n->threads[at].parent) {
    for (uint32_t i = n->mapping_count; i-- > 0;) {
      const mapping_t *a = &n->mappings[i];
      if (a->process != n->threads[at].process) continue;
      if (a->path == NO_PATH) return NULL;
      if (pc >= a->start && pc < a->end) return a;
    }
  }
  return NULL;
}

static char *copy(const char *text) {
  char *s = text ? strdup(text) : NULL;
  if (text && !s) abort();
  return s;
}

static void free_frame(frame_t *f) { free(f->function), free(f->file), free(f->object); }

static frame_t name_code(const names_t *n, uint32_t thread, uint64_t pc) {
  const mapping_t *a = find_mapping(n, thread, pc);
  if (!a) return (frame_t){.offset = pc};
  const file_t *file = &n->files[a->path];
  frame_t f = {.object = copy(file->path), .offset = pc - a->start + a->offset};
  uint64_t address;
  place_t place;
  if (!file->symbols || !symbols_address(file->symbols, f.offset, &address)) return f;
  if (!symbols_place(file->symbols, address, &place)) return f;
  f.function = copy(place.function);
  f.file = copy(place.file);
  f.line = place.line;
  return f;
}

static bool has_source(const names_t *n, uint32_t thread, uint64_t pc) {
  frame_t f = name_code(n, thread, pc);
  bool known = f.file != NULL;
  free_frame(&f);
  return known;
}

static trace_t name_stack(const names_t *n, uint32_t thread, uint64_t pc, const uint64_t *back, uint32_t depth) {
  trace_t s = {0};
  s.frame[s.count++] = name_code(n, thread, pc);
  // A return address points behind the call. One byte before it is still the call.
  for (uint32_t i = 0; i < depth && s.count < MAX_FRAMES; i++) s.frame[s.count++] = name_code(n, thread, back[i] - 1);
  while (s.own < s.count && !s.frame[s.own].file) s.own++;
  if (s.own == s.count)
    for (s.own = 0; s.own < s.count - 1 && !s.frame[s.own].function;) s.own++;
  return s;
}

static void name_memory(const names_t *n, uint32_t thread, uint64_t va, char *out, size_t size) {
  // Data has the same distance to code in memory as in the file, so code tells where it is.
  for (uint32_t at = thread; at != NOBODY; at = n->threads[at].parent) {
    for (uint32_t i = n->mapping_count; i-- > 0;) {
      const mapping_t *a = &n->mappings[i];
      if (a->process != n->threads[at].process || a->path == NO_PATH || !n->files[a->path].symbols) continue;
      const char *name;
      uint64_t address, offset, length;
      if (!symbols_address(n->files[a->path].symbols, a->offset, &address)) continue;
      if (!symbols_object(n->files[a->path].symbols, va - a->start + address, &name, &offset, &length)) continue;
      if (offset) snprintf(out, size, "%s+%llu", name, (unsigned long long)offset);
      else snprintf(out, size, "%s", name);
      return;
    }
  }
  snprintf(out, size, "0x%llx", (unsigned long long)va);
}

// ---- choosing what to tell ----

static const entry_t *entry_at(const watch_t *w, uint64_t i) { return &w->entries[i % MOST_ENTRIES]; }

static uint64_t first_entry(const watch_t *w) { return w->entry_count > MOST_ENTRIES ? w->entry_count - MOST_ENTRIES : 0; }

// The first entry that was written down after this moment.
static uint64_t entry_after(const watch_t *w, uint64_t order) {
  uint64_t low = first_entry(w), high = w->entry_count;
  while (low < high) {
    uint64_t mid = (low + high) / 2;
    if (entry_at(w, mid)->order < order) low = mid + 1;
    else high = mid;
  }
  return low;
}

static bool writes(const entry_t *e) { return e->access.kind == ACCESS_WRITE || e->access.kind == ACCESS_ATOMIC; }

typedef struct {
  uint32_t thread;         // who was stopped
  uint64_t from, to;       // the entries that others made meanwhile
  uint64_t before, after;  // its own entries around that, or NONE
  uint32_t granule;
} pause_t;
#define NONE UINT64_MAX

enum { NEARBY = 400 };     // how many of its own entries to look at on either side

// What did others do to memory that the stopped thread used just before or right after? The
// closest such piece of memory is the one the bug is about. The inside of a lock counts less
// than what the program itself reads and writes.
static bool find_conflict(const watch_t *w, const names_t *n, pause_t *p) {
  map_t others = {0};
  int best = 1000000;
  for (uint64_t i = p->from; i < p->to; i++) {
    const entry_t *e = entry_at(w, i);
    if (e->thread != p->thread) *map_put(&others, (uint64_t)e->granule + 1) |= writes(e) ? 3 : 1;
  }
  uint64_t before[NEARBY], after[NEARBY];
  int before_count = 0, after_count = 0;
  for (uint64_t i = p->from; i-- > first_entry(w) && before_count < NEARBY;)
    if (entry_at(w, i)->thread == p->thread) before[before_count++] = i;
  for (uint64_t i = p->to; i < w->entry_count && after_count < NEARBY; i++)
    if (entry_at(w, i)->thread == p->thread) after[after_count++] = i;

  for (int side = 0; side < 2; side++) {
    const uint64_t *near = side ? before : after;
    for (int k = 0; k < (side ? before_count : after_count); k++) {
      const entry_t *e = entry_at(w, near[k]);
      uint32_t *seen = map_get(&others, (uint64_t)e->granule + 1);
      if (!seen || !((*seen & 2) || writes(e))) continue;
      uint64_t twin = NONE;  // the same memory on the other side
      const uint64_t *far = side ? after : before;
      int distance = 0;
      for (int j = 0; j < (side ? after_count : before_count) && twin == NONE; j++)
        if (entry_at(w, far[j])->granule == e->granule) twin = far[j], distance = j;
      int score = 4 * k + (twin == NONE ? 60 : distance) + (side ? 40 : 0);
      if (score >= best || (score += has_source(n, p->thread, e->access.pc) ? 0 : 200) >= best) continue;
      best = score;
      p->granule = e->granule;
      p->after = side ? twin : near[k];
      p->before = side ? near[k] : twin;
    }
  }
  free(others.entries);
  return best < 1000000;
}

typedef struct {
  step_t *steps;
  uint64_t *orders;
  uint32_t count, cap;
} telling_t;

static step_t *tell(telling_t *t, uint64_t order, step_t step) {
  uint32_t at = t->count;
  while (at && t->orders[at - 1] > order) at--;
  if (at && t->orders[at - 1] == order && t->steps[at - 1].kind == step.kind) return NULL;  // told already
  if (t->count == t->cap) {
    t->cap = t->cap ? t->cap * 2 : 32;
    t->steps = realloc(t->steps, t->cap * sizeof *t->steps);
    t->orders = realloc(t->orders, t->cap * sizeof *t->orders);
    if (!t->steps || !t->orders) abort();
  }
  memmove(t->steps + at + 1, t->steps + at, (t->count - at) * sizeof *t->steps);
  memmove(t->orders + at + 1, t->orders + at, (t->count - at) * sizeof *t->orders);
  t->count++;
  t->orders[at] = order;
  t->steps[at] = step;
  return &t->steps[at];
}

static step_t *tell_access(telling_t *t, const names_t *n, const entry_t *e) {
  step_t step = {.kind = STEP_ACCESS, .thread = e->thread, .access = e->access.kind, .size = e->access.size,
                 .address = e->access.va, .value = e->access.value, .old = e->access.old};
  step_t *s = tell(t, e->order, step);
  if (!s) return NULL;
  name_memory(n, e->thread, e->access.va, s->memory, sizeof s->memory);
  s->stack = name_stack(n, e->thread, e->access.pc, e->back, e->depth);
  return s;
}

static void tell_system(telling_t *t, const names_t *n, const system_t *c) {
  syscall_t info = syscall_info(c->number);
  step_t *s = tell(t, c->order, (step_t){.kind = STEP_SYSCALL, .thread = c->thread});
  if (!s) return;
  char argument[100] = "", result[40] = "";
  if (info.path >= 0) snprintf(argument, sizeof argument, "\"%s\"", c->path);
  else if (info.fd >= 0) snprintf(argument, sizeof argument, "%d", (int)c->arg[info.fd]);
  if (c->returned) snprintf(result, sizeof result, " = %lld", (long long)c->result);
  if (info.name) snprintf(s->call, sizeof s->call, "%s(%s)%s", info.name, argument, result);
  else snprintf(s->call, sizeof s->call, "system call %llu%s", (unsigned long long)c->number, result);
  s->stack = name_stack(n, c->thread, c->pc, c->back, c->depth);
}

// Threads and processes can also disturb each other through the kernel, for example through a
// file. Shows what the others asked of it while a thread was stopped, and what that thread
// asked just before and after.
static void tell_systems(telling_t *t, const names_t *n, const watch_t *w, uint32_t thread, uint64_t from, uint64_t to, bool same_path_only) {
  uint64_t first = w->system_count > MOST_SYSTEMS ? w->system_count - MOST_SYSTEMS : 0;
  const system_t *before = NULL, *after = NULL;
  uint32_t shown = 0;
  for (uint64_t i = first; i < w->system_count; i++) {
    const system_t *c = &w->systems[i % MOST_SYSTEMS];
    if (syscall_info(c->number).boring) continue;
    if (c->thread == thread && c->order < from) before = c;
    if (c->thread == thread && c->order > to && !after) after = c;
  }
  const char *path = before && before->path[0] ? before->path : after ? after->path : "";
  for (int same = 1; same >= same_path_only && !shown; same--) {
    for (uint64_t i = first; i < w->system_count && shown < 5; i++) {
      const system_t *c = &w->systems[i % MOST_SYSTEMS];
      if (c->order < from || c->order > to || c->thread == thread || syscall_info(c->number).boring) continue;
      if (same && (!*path || strcmp(c->path, path))) continue;
      tell_system(t, n, c);
      shown++;
    }
  }
  if (!shown) return;
  if (before) tell_system(t, n, before);
  if (after) tell_system(t, n, after);
}

static uint32_t loser(const change_t *c) { return c->choice.why == WHY_BLOCK ? c->choice.dull : c->choice.from; }

// Returns whether something that others did to memory explains why this pause matters.
static bool tell_pause(telling_t *t, const names_t *n, const watch_t *w, const change_t *stop, uint64_t end) {
  uint32_t thread = loser(stop);
  pause_t p = {.thread = thread, .from = entry_after(w, stop->order), .to = entry_after(w, end), .before = NONE, .after = NONE};
  step_t *s = tell(t, stop->order, (step_t){.kind = STEP_STOP, .thread = thread, .why = stop->choice.why, .delay = stop->delay});
  if (s) s->stack = name_stack(n, thread, stop->pc, stop->back, stop->depth);
  if (end != NONE && w->threads[thread].resumed > end) tell(t, end, (step_t){.kind = STEP_GO, .thread = thread});
  if (!find_conflict(w, n, &p)) return false;
  if (p.before != NONE) tell_access(t, n, entry_at(w, p.before));
  if (p.after != NONE) tell_access(t, n, entry_at(w, p.after));

  // The last write is what the stopped thread will find. The rest is shown if it is short.
  uint64_t last_write = NONE;
  uint32_t total = 0, shown = 0;
  for (uint64_t i = p.from; i < p.to; i++) {
    const entry_t *e = entry_at(w, i);
    if (e->granule != p.granule || e->thread == thread) continue;
    if (writes(e)) last_write = i;
    total++;
  }
  for (uint64_t i = p.from; i < p.to; i++) {
    const entry_t *e = entry_at(w, i);
    if (e->granule != p.granule || e->thread == thread) continue;
    if (total <= 4 || i == last_write) {
      tell_access(t, n, e);
    } else if (!shown++) {
      step_t *skipped = tell(t, e->order, (step_t){.kind = STEP_SKIPPED, .thread = e->thread, .skipped = total - (last_write != NONE)});
      if (skipped) name_memory(n, e->thread, e->access.va, skipped->memory, sizeof skipped->memory);
    }
  }
  return has_source(n, thread, entry_at(w, p.after != NONE ? p.after : p.before)->access.pc);
}

// ---- comparing with a run that passes ----

static uint64_t entry_key(const thread_t *threads, const entry_t *e) {
  return mix(mix(threads[e->thread].name, e->access.pc), e->nth);
}

// The last value that the thread which failed has read and that it would not have read in a
// run that passes: most likely what made it fail.
static bool tell_difference(telling_t *t, const names_t *n, const watch_t *w, const watch_t *passing, const names_t *passing_names, uint32_t culprit) {
  bool found = false;
  map_t there = {0};       // entries of the passing run, plus one, by their key
  uint64_t base = first_entry(passing);
  for (uint64_t i = base; i < passing->entry_count; i++) {
    const entry_t *e = entry_at(passing, i);
    *map_put(&there, entry_key(passing_names->threads, e)) = (uint32_t)(i - base) + 1;
  }
  for (uint64_t i = w->entry_count; i-- > first_entry(w);) {
    const entry_t *e = entry_at(w, i);
    if (e->thread != culprit || e->access.kind == ACCESS_WRITE) continue;
    uint32_t *at = map_get(&there, entry_key(n->threads, e));
    if (!at || !has_source(n, e->thread, e->access.pc)) continue;
    const entry_t *other = entry_at(passing, base + *at - 1);
    if (other->access.old == e->access.old) continue;
    step_t *s = tell_access(t, n, e);
    for (uint32_t k = 0; !s && k < t->count; k++)
      if (t->orders[k] == e->order && t->steps[k].kind == STEP_ACCESS) s = &t->steps[k];
    if (!s) break;
    found = s->differs = true;
    s->expected = other->access.old;
    s->writer = NOBODY;
    for (uint64_t k = base + *at - 1; k-- > base && s->writer == NOBODY;) {
      const entry_t *writer = entry_at(passing, k);
      if (writer->granule != other->granule || !writes(writer)) continue;
      s->writer = writer->thread;
      s->writer_stack = name_stack(passing_names, writer->thread, writer->access.pc, writer->back, writer->depth);
    }
    break;
  }
  free(there.entries);
  return found;
}

// When the thread that lost the processor in this change gets it back.
static uint64_t end_of_pause(const watch_t *w, uint32_t change) {
  uint32_t thread = loser(&w->changes[change]);
  if (w->changes[change].choice.to == thread) return w->changes[change].order;
  for (uint32_t i = change + 1; i < w->change_count; i++)
    if (w->changes[i].choice.to == thread) return w->changes[i].order;
  return NONE;
}

static bool idle_between(const watch_t *w, uint32_t thread, uint64_t from, uint64_t to) {
  for (uint64_t i = entry_after(w, from); i < w->entry_count && entry_at(w, i)->order < to; i++)
    if (entry_at(w, i)->thread == thread) return false;
  return true;
}

static bool is_departure(const departures_t *d, const change_t *c) {
  if (c->choice.why == WHY_POINT) return true;
  return d->count && c->choice.to != c->choice.dull;
}

// A thread is called by the outermost function whose source is known: the one it was started
// with. Returns false if it never came that far.
static bool name_actor(actor_t *a, const names_t *n, uint32_t thread, const tracked_t *t) {
  uint32_t depth = UINT32_MAX;
  for (uint32_t i = 0; i < t->outer_count; i++) {
    if (t->outer[i].depth >= depth) continue;
    frame_t f = name_code(n, thread, t->outer[i].target);
    if (f.function && f.file) {
      snprintf(a->name, sizeof a->name, "%s", f.function);
      depth = t->outer[i].depth;
    }
    free_frame(&f);
  }
  return depth != UINT32_MAX;
}

// The end of one thread, by a signal or by exit(), ends all threads of its process. The first
// one to go is the one that caused it.
static uint32_t find_culprit(const names_t *n, int64_t exit_code) {
  uint32_t culprit = NOBODY, first = 0;
  while (first < n->thread_count && (n->threads[first].system || !n->threads[first].ended)) first++;
  for (uint32_t i = first; i < n->thread_count; i++) {
    const thread_t *t = &n->threads[i];
    if (t->process != n->threads[first].process || !t->ended || t->end_code != exit_code) continue;
    if (culprit == NOBODY || t->ended < n->threads[culprit].ended) culprit = i;
  }
  return culprit;
}

static uint32_t index_of(const names_t *n, uint32_t name) {
  for (uint32_t i = 0; i < n->thread_count; i++)
    if (n->threads[i].name == name) return i;
  return NOBODY;
}

static void keep_names(names_t *n, machine_t *m) {
  *n = (names_t){.m = m, .mapping_count = m->mapping_count, .thread_count = m->schedule.thread_count};
  n->mappings = malloc(n->mapping_count * sizeof *n->mappings + 1);
  n->threads = malloc(n->thread_count * sizeof *n->threads + 1);
  if (!n->mappings || !n->threads) abort();
  memcpy(n->mappings, m->mappings, n->mapping_count * sizeof *n->mappings);
  memcpy(n->threads, m->schedule.threads, n->thread_count * sizeof *n->threads);
}

story_t *explain(box_t *b, const departures_t *departures) {
  machine_t *m = b->m;
  watch_t w = {0}, passing = {0};
  names_t n, passing_names;
  outcome_t normal = watch(b, &(departures_t){0}, &passing);
  keep_names(&passing_names, m);
  map_t also = {0};
  for (uint64_t i = first_entry(&passing); i < passing.entry_count; i++) *map_put(&also, entry_at(&passing, i)->access.pc) = 1;
  w.also = &also;
  story_t *story = calloc(1, sizeof *story);
  if (!story) abort();
  story->outcome = watch(b, departures, &w);
  story->output = copy(m->text[TEXT_OUTPUT].data ? m->text[TEXT_OUTPUT].data : "");
  story->culprit = NOBODY;

  keep_names(&n, m);
  read_files(b, &n);
  passing_names.files = n.files;
  passing_names.file_count = n.file_count;
  if (story->outcome.reason == STOP_EXIT) story->culprit = find_culprit(&n, story->outcome.exit_code);

  telling_t telling = {0};
  bool differs = story->culprit != NOBODY && !outcome_fails(&normal) &&
                 tell_difference(&telling, &n, &w, &passing, &passing_names, story->culprit);
  for (uint32_t i = 0; i < w.change_count; i++) {
    if (!is_departure(departures, &w.changes[i])) continue;
    uint32_t stop = i;
    uint64_t end = NONE;
    for (;;) {
      end = end_of_pause(&w, i);
      // A thread that is stopped again before it could do anything was stopped only once.
      uint32_t next = i + 1;
      while (next < w.change_count && !is_departure(departures, &w.changes[next])) next++;
      if (end == NONE || next == w.change_count || loser(&w.changes[next]) != loser(&w.changes[stop])) break;
      if (!idle_between(&w, loser(&w.changes[stop]), end, w.changes[next].order)) break;
      i = next;
    }
    if (!tell_pause(&telling, &n, &w, &w.changes[stop], end))
      tell_systems(&telling, &n, &w, loser(&w.changes[stop]), w.changes[stop].order, end, differs);
  }
  story->steps = telling.steps;
  story->step_count = telling.count;
  free(telling.orders);

  story->actors = calloc(n.thread_count + 1, sizeof *story->actors);
  if (!story->actors) abort();
  story->actor_count = n.thread_count;
  uint32_t number = 0;
  for (uint32_t i = 0; i < n.thread_count; i++) {
    const thread_t *t = &n.threads[i];
    actor_t *a = &story->actors[i];
    *a = (actor_t){.pid = t->pid, .process = t->process, .alive = !t->ended, .number = t->system ? 0 : ++number};
    if (t->system) continue;
    uint64_t back[MAX_FRAMES], pc = t->ended ? t->end_pc : w.threads[i].pc;
    a->in_system = w.threads[i].in_system;
    a->signal = t->ended ? (int)(t->end_code & 0x7f) : 0;
    uint8_t depth = near_calls(&w.threads[i], back, MAX_FRAMES);
    a->stack = name_stack(&n, i, pc, back, depth);
    if (number == 1) {
      snprintf(a->name, sizeof a->name, "main");
    } else if (!name_actor(a, &n, i, &w.threads[i])) {
      uint32_t there = index_of(&passing_names, t->name);
      if (there == NOBODY || !name_actor(a, &passing_names, there, &passing.threads[there]))
        snprintf(a->name, sizeof a->name, "%s", w.threads[i].comm);
    }
  }

  for (uint32_t i = 0; i < n.file_count; i++) {
    if (n.files[i].symbols) symbols_close(n.files[i].symbols);
    free(n.files[i].bytes.data);
  }
  free(n.files), free(n.mappings), free(n.threads);
  free(passing_names.mappings), free(passing_names.threads);
  watch_free(&w), watch_free(&passing);
  free(also.entries);
  return story;
}

static void free_stack(trace_t *s) {
  for (uint32_t i = 0; i < s->count; i++) free_frame(&s->frame[i]);
}

void story_free(story_t *s) {
  for (uint32_t i = 0; i < s->step_count; i++) free_stack(&s->steps[i].stack), free_stack(&s->steps[i].writer_stack);
  for (uint32_t i = 0; i < s->actor_count; i++) free_stack(&s->actors[i].stack);
  free(s->steps), free(s->actors), free(s->output), free(s);
}
