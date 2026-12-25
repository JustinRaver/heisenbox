#include "explain.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "syscalls.h"
#include "watch.h"

typedef struct {
  const watch_t *w;
  const names_t *n;
  story_t *story;
  uint32_t block_of[MOST_PIECES];  // the pieces of the story
  uint64_t *orders;        // of the steps of the story
  uint32_t cap;
  const entry_t *decisive; // what the thread that failed has read and would not have read in a run that passes, or null
  bool in_lines;           // the lines of a script tell what happens, so the memory of its interpreter does not matter
} telling_t;

// ---- names of memory ----

// An address as a thread sees it at some moment.
typedef struct {
  uint32_t thread, age, block;
  uint64_t order, va;
  uint8_t size;  // 0 if unknown
} address_t;

static address_t address_of(const entry_t *e) { return (address_t){.thread = e->thread, .age = e->age, .block = e->block, .order = e->order, .va = e->access.va, .size = e->access.size}; }

static int32_t process_of(const telling_t *t, uint32_t thread) { return t->n->threads[thread].process; }

static bool name_block(telling_t *t, uint32_t block, uint64_t va, char *out, size_t size) {
  story_t *s = t->story;
  uint32_t i = 0;
  if (block == NO_BLOCK) return false;
  const block_t *b = &t->w->heap.blocks[block];
  while (i < s->piece_count && t->block_of[i] != block) i++;
  if (i == MOST_PIECES) return false;
  if (i == s->piece_count) {
    t->block_of[s->piece_count++] = block;
    s->pieces[i] = (piece_t){.size = b->size, .maker = b->maker, .freer = NOBODY};
    s->pieces[i].made_at = name_stack(t->n, b->maker, b->made_at.age, b->made_at.pc, b->made_at.back, b->made_at.depth);
    if (b->freed != NEVER) {
      s->pieces[i].freer = b->freer;
      s->pieces[i].freed_at = name_stack(t->n, b->freer, b->freed_at.age, b->freed_at.pc, b->freed_at.back, b->freed_at.depth);
    }
  }
  uint64_t offset = va - b->start;
  if (offset) snprintf(out, size, "block %c+%llu", 'A' + (int)i, (unsigned long long)offset);
  else snprintf(out, size, "block %c", 'A' + (int)i);
  return true;
}

// Whether something else has come to the address of a mapping since it was made, when the machine had
// `age` mappings. The process may have it from the one that made this process.
static bool is_replaced(const telling_t *t, const address_t *a, int32_t maker, uint32_t age) {
  int32_t self = process_of(t, a->thread);
  uint64_t from, to;
  for (uint64_t i = first_system(t->w); i < t->w->system_count; i++) {
    const system_t *c = system_at(t->w, i);
    if (c->order > a->order) break;
    int32_t process = process_of(t, c->thread);
    if (c->age < age || (process != self && (process != maker || c->order > t->w->threads[a->thread].born))) continue;
    if (syscall_takes_memory(c->number, c->arg, &from, &to) && c->number != MPROTECT && a->va >= from && a->va < to) return true;
    if (syscall_replaces_memory(c->number, c->arg, c->result, &from, &to) && a->va >= from && a->va < to) return true;
  }
  return false;
}

// A file that programs have mapped to share it.
static bool name_shared_file(const telling_t *t, const address_t *a, char *out, size_t size) {
  mappings_t w = {t->n, a->thread, a->age};
  for (const mapping_t *m; (m = next_mapping(&w));) {
    if (m->code || a->va < m->start || a->va >= m->end) continue;
    if (is_replaced(t, a, m->process, w.age + 1)) return false;
    const char *path = t->n->files->list[m->path].path, *slash = strrchr(path, '/');
    snprintf(out, size, "%s+%llu", slash ? slash + 1 : path, (unsigned long long)(a->va - m->start + m->offset));
    return true;
  }
  return false;
}

static bool on_stack(const telling_t *t, uint32_t thread, uint64_t va) {
  const tracked_t *owner = &t->w->threads[thread];
  return owner->stack_high && va >= owner->stack_low && va <= owner->stack_high;
}

// Stacks are used again when their threads have ended. So the thread itself comes first, then those that
// lived at that moment, the youngest first, then the others.
static bool name_stack_memory(const telling_t *t, const address_t *a, char *out, size_t size) {
  uint64_t here;
  if (name_object(t->n, a->thread, a->age, "runtime.g0", &here)) return false;  // threads of Go go from stack to stack
  if (on_stack(t, a->thread, a->va)) {
    snprintf(out, size, "0x%llx on its own stack", (unsigned long long)a->va);
    return true;
  }
  for (int alive = 1; alive >= 0; alive--) {
    for (uint32_t i = t->n->thread_count; i-- > 0;) {
      const tracked_t *owner = &t->w->threads[i];
      bool lives = owner->born <= a->order && !(owner->has_ended && owner->ended <= a->order);
      if (lives != alive || owner->born > a->order || process_of(t, i) != process_of(t, a->thread) || !on_stack(t, i, a->va)) continue;
      snprintf(out, size, "0x%llx on the stack of thread %u%s", (unsigned long long)a->va, t->story->actors[i].number, lives ? "" : ", which has ended");
      return true;
    }
  }
  return false;
}

static void name_memory(telling_t *t, const address_t *a, char *out, size_t size) {
  if (name_variable(t->n, a->thread, a->age, a->va, a->size, out, size) || name_block(t, a->block, a->va, out, size) ||
      name_shared_file(t, a, out, size) || name_stack_memory(t, a, out, size))
    return;
  snprintf(out, size, "0x%llx", (unsigned long long)a->va);
}

static void name_target(telling_t *t, const entry_t *e, uint64_t value, uint32_t block, char *out, size_t size) {
  bool address = e->access.size == 8 && value % 8 == 0;
  if (!address || (!name_variable(t->n, e->thread, e->age, value, 0, out, size) && !name_block(t, block, value, out, size))) *out = 0;
}

// ---- choosing what to tell ----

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
  uint32_t granule, bytes; // the memory
} pause_t;
#define NONE UINT64_MAX

enum { NEARBY = 400 };     // how many of its own entries to look at on either side

static trace_t stack_of(const names_t *n, const entry_t *e) {
  trace_t stack = name_stack(n, e->thread, e->age, e->access.pc, e->back, e->depth);
  if (e->access.by_kernel) stack.system = syscall_info(e->system).name;
  return stack;
}

static bool own_code(const names_t *n, const entry_t *e) { return source_of(n, e->thread, e->age, e->access.pc) == OWN_SOURCE; }

static bool called_by_own_code(const names_t *n, const entry_t *e) {
  trace_t stack = stack_of(n, e);
  bool own = false;
  for (uint32_t i = 0; i < stack.count; i++) own |= stack.frame[i].source == OWN_SOURCE;
  free_trace(&stack);
  return own;
}

// Memory that the user's own code reads and writes matters more than what a library does with
// it, and the inside of a lock or of malloc matters least.
enum { HEADER_REMOTENESS = 100, LIBRARY_REMOTENESS = 200, ATOMIC_REMOTENESS = 300, ALLOCATOR_REMOTENESS = 350, FOREIGN = 1000 };

static int remoteness(const names_t *n, const entry_t *e, bool atomic) {
  if (e->by_allocator) return ALLOCATOR_REMOTENESS;
  enum source source = source_of(n, e->thread, e->age, e->access.pc);
  return source == OWN_SOURCE ? 0 : atomic ? ATOMIC_REMOTENESS : source == HEADER_SOURCE || e->access.by_kernel ? HEADER_REMOTENESS : LIBRARY_REMOTENESS;
}

static bool touches(const entry_t *e, const pause_t *p) { return e->granule == p->granule && bytes_of(&e->access) & p->bytes; }

// Its nearest entries before (`step` is -1) or after a moment, with their distances. What libraries do for
// their own purposes takes many steps, but does not make the rest more distant.
typedef struct {
  uint64_t entry[NEARBY];
  int distance[NEARBY], count;
} near_t;

static void find_near(const telling_t *t, uint32_t thread, uint64_t from, int step, near_t *near) {
  const watch_t *w = t->w;
  int distance = 0;
  near->count = 0;
  for (uint64_t i = from; i >= first_entry(w) && i < w->entry_count && near->count < NEARBY; i += (uint64_t)(int64_t)step) {
    const entry_t *e = entry_at(w, i);
    if (e->thread != thread) continue;
    near->entry[near->count] = i;
    near->distance[near->count++] = distance;
    distance += remoteness(t->n, e, false) <= HEADER_REMOTENESS;
  }
}

// What did others do to memory that the stopped thread used just before or right after? If it is not
// the memory with the decisive value, then the closest piece of memory is the one the bug is about.
// A write that changes nothing does nothing. Returns the remoteness, or FOREIGN if there is nothing.
static int find_conflict(const pause_t *p, const telling_t *t, bool look_before, bool look_after, const entry_t *preferred, pause_t *best) {
  enum { BYTES = 0xff, CHANGED = 8, BY_ATOMIC = 1 << 16 };
  const watch_t *w = t->w;
  map_t others = {0};
  int lowest = INT_MAX, found_remoteness = FOREIGN;
  for (uint64_t i = p->from; i < p->to; i++) {
    const entry_t *e = entry_at(w, i);
    if (e->thread == p->thread) continue;
    bool atomic = e->access.kind == ACCESS_ATOMIC || e->access.kind == ACCESS_ATOMIC_READ;
    *map_put(&others, (uint64_t)e->granule + 1) |= bytes_of(&e->access) | (writes(e) ? changed_bytes(&e->access) << CHANGED : 0) | (atomic ? BY_ATOMIC : 0);
  }
  near_t before, after;
  find_near(t, p->thread, p->from - 1, -1, &before);
  find_near(t, p->thread, p->to, 1, &after);

  for (int side = look_after ? 0 : 1; side < (look_before ? 2 : 1); side++) {
    const near_t *near = side ? &before : &after, *far = side ? &after : &before;
    for (int k = 0; k < near->count; k++) {
      const entry_t *e = entry_at(w, near->entry[k]);
      const uint32_t *seen = map_get(&others, (uint64_t)e->granule + 1);
      uint32_t common = !seen ? 0 : (bytes_of(&e->access) & *seen >> CHANGED & BYTES) | (writes(e) ? changed_bytes(&e->access) & *seen & BYTES : 0);
      if (!common) continue;
      pause_t found = *p;
      found.granule = e->granule;
      found.bytes = common;
      uint64_t twin = NONE;  // the same memory on the other side
      int distance = 60;
      for (int j = 0; j < far->count && twin == NONE; j++)
        if (touches(entry_at(w, far->entry[j]), &found)) twin = far->entry[j], distance = far->distance[j];
      int score = 4 * near->distance[k] + distance + (side ? 40 : 0) + (preferred && touches(preferred, &found) ? 0 : FOREIGN);
      if (score >= lowest) continue;
      int remote = remoteness(t->n, e, *seen & BY_ATOMIC);
      if (score + remote >= lowest) continue;
      lowest = score + remote;
      found_remoteness = remote;
      found.after = side ? twin : near->entry[k];
      found.before = side ? near->entry[k] : twin;
      *best = found;
    }
  }
  free(others.entries);
  return found_remoteness;
}

static step_t *insert_step(telling_t *t, uint32_t at, uint64_t order, step_t step) {
  story_t *s = t->story;
  if (s->step_count == t->cap) {
    t->cap = t->cap ? t->cap * 2 : 32;
    s->steps = realloc(s->steps, t->cap * sizeof *s->steps);
    t->orders = realloc(t->orders, t->cap * sizeof *t->orders);
    if (!s->steps || !t->orders) abort();
  }
  memmove(s->steps + at + 1, s->steps + at, (s->step_count - at) * sizeof *s->steps);
  memmove(t->orders + at + 1, t->orders + at, (s->step_count - at) * sizeof *t->orders);
  s->step_count++;
  t->orders[at] = order;
  s->steps[at] = step;
  return &s->steps[at];
}

static step_t *tell(telling_t *t, uint64_t order, step_t step) {
  const story_t *s = t->story;
  uint32_t at = s->step_count;
  while (at && t->orders[at - 1] > order) at--;
  if (at && t->orders[at - 1] == order && step.kind == STEP_STOP && s->steps[at - 1].kind == STEP_GO) at--;  // one stops, then another goes on
  if (at && t->orders[at - 1] == order && s->steps[at - 1].kind == step.kind && s->steps[at - 1].thread == step.thread) return NULL;  // told already
  return insert_step(t, at, order, step);
}

static bool after_free(const telling_t *t, const entry_t *e, const trace_t *stack) {
  if (e->block == NO_BLOCK || t->w->heap.blocks[e->block].freed >= e->order || e->by_allocator) return false;
  for (uint32_t i = 0; i < stack->count; i++)
    if (stack->frame[i].source != OWN_SOURCE && allocator_part(stack->frame[i].function)) return false;
  return true;
}

static step_t *tell_access(telling_t *t, const entry_t *e) {
  const access_t *a = &e->access;
  step_t step = {.kind = STEP_ACCESS, .thread = e->thread, .access = a->kind, .size = a->size, .has_sign = a->has_sign,
                 .by_kernel = a->by_kernel, .address = a->va, .value = a->value, .old = a->old};
  step_t *s = tell(t, e->order, step);
  if (!s) return NULL;
  address_t address = address_of(e);
  name_memory(t, &address, s->memory, sizeof s->memory);
  name_target(t, e, s->value, e->target, s->target, sizeof s->target);
  if (s->old != s->value) name_target(t, e, s->old, e->old_target, s->old_target, sizeof s->old_target);
  s->stack = stack_of(t->n, e);
  s->after_free = after_free(t, e, &s->stack);
  return s;
}

// A call that waited has got its result from something that happened meanwhile, so it is told
// when it returns.
static uint64_t moment_of(const system_t *c) { return c->waited && c->returned ? c->returned_at : c->order; }

static void tell_system(telling_t *t, const system_t *c) {
  syscall_t info = syscall_info(c->number);
  step_t *s = tell(t, moment_of(c), (step_t){.kind = STEP_SYSCALL, .thread = c->thread});
  if (!s) return;
  char argument[100] = "", result[40] = "";
  uint64_t from, to;
  if (info.path >= 0) snprintf(argument, sizeof argument, "\"%s\"", c->path);
  else if (info.fd >= 0) snprintf(argument, sizeof argument, "%d", (int)c->arg[info.fd]);
  else if (syscall_takes_memory(c->number, c->arg, &from, &to)) snprintf(argument, sizeof argument, "0x%llx, %llu", (unsigned long long)from, (unsigned long long)(to - from));
  const char *error = error_name(c->result);
  if (c->returned && error) snprintf(result, sizeof result, " = -1 %s", error);
  else if (c->returned && c->number != MMAP) snprintf(result, sizeof result, " = %lld", (long long)c->result);
  if (info.name) snprintf(s->call, sizeof s->call, "%s(%s)%s", info.name, argument, result);
  else snprintf(s->call, sizeof s->call, "system call %llu%s", (unsigned long long)c->number, result);
  s->stack = name_stack(t->n, c->thread, c->age, c->pc, c->back, c->depth);
  s->stack.system = info.name;
}

// Threads and processes can also disturb each other through the kernel, for example through a
// file. Shows what the others asked of it while a thread was stopped, and what that thread
// asked just before and after.
static void tell_systems(telling_t *t, uint32_t thread, uint64_t from, uint64_t to, bool same_path_only) {
  const watch_t *w = t->w;
  const system_t *before = NULL, *after = NULL;
  uint32_t shown = 0;
  for (uint64_t i = first_system(w); i < w->system_count; i++) {
    const system_t *c = system_at(w, i);
    if (syscall_info(c->number).boring) continue;
    if (c->thread == thread && c->order < from) before = c;
    if (c->thread == thread && c->order > to && !after) after = c;
  }
  const char *path = before && before->path[0] ? before->path : after ? after->path : "";
  for (int same = 1; same >= same_path_only && !shown; same--) {
    for (uint64_t i = first_system(w); i < w->system_count && shown < 5; i++) {
      const system_t *c = system_at(w, i);
      bool begins = c->order >= from && c->order <= to, ends = moment_of(c) >= from && moment_of(c) <= to;
      if (!(begins || ends) || c->thread == thread || syscall_info(c->number).boring) continue;
      if (same && (!*path || strcmp(c->path, path))) continue;
      tell_system(t, c);
      shown++;
    }
  }
  if (!shown) return;
  if (before) tell_system(t, before);
  if (after) tell_system(t, after);
}

// Before a variable on a stack exists, its memory serves for other things. What the owner overwrites there, before
// anybody else has seen it, means nothing.
static bool is_overwritten(const telling_t *t, const pause_t *p, uint64_t entry) {
  const entry_t *e = entry_at(t->w, entry);
  if (!writes(e) || !on_stack(t, e->thread, e->access.va)) return false;
  for (uint64_t i = entry + 1; i < p->to; i++) {
    const entry_t *next = entry_at(t->w, i);
    if (!touches(next, p)) continue;
    return next->thread == e->thread && writes(next) && next->access.va <= e->access.va &&
           next->access.va + next->access.size >= e->access.va + e->access.size;
  }
  return false;
}

static bool is_listed(const char *list, const char *name) {
  size_t length = strlen(name);
  for (const char *at = list; (at = strstr(at, name)); at++)
    if ((at == list || at[-1] == ' ') && (!at[length] || at[length] == ',')) return true;
  return false;
}

static bool is_shown(const telling_t *t, const pause_t *p, uint64_t entry) {
  const entry_t *e = entry_at(t->w, entry);
  return e->thread != p->thread && touches(e, p) && !is_overwritten(t, p, entry);
}

// Names what the skipped uses have used, because they can be uses of neighbours. From the same address on, few
// different sizes are possible, so most names are known after the first uses.
static void name_skipped(telling_t *t, const pause_t *p, uint64_t last_write, char *out, size_t size) {
  enum { MOST_PLACES = 32 };
  static const char more[] = ", ...";
  address_t places[MOST_PLACES];
  size_t used = 0, count = 0;
  for (uint64_t i = p->from; i < p->to; i++) {
    if (i == last_write || !is_shown(t, p, i)) continue;
    address_t a = address_of(entry_at(t->w, i));
    bool known = false;
    for (size_t j = 0; j < count && !known; j++)
      known = places[j].va == a.va && places[j].size == a.size && places[j].block == a.block && places[j].thread == a.thread;
    if (known) continue;
    char name[sizeof((step_t *)0)->memory];
    name_memory(t, &a, name, sizeof name - strlen(more));
    size_t length = strlen(name) + (used ? 2 : 0);
    if (count == MOST_PLACES || used + length + sizeof more > size) {
      memcpy(out + used, more, sizeof more);
      return;
    }
    places[count++] = a;
    if (used && is_listed(out, name)) continue;
    used += (size_t)snprintf(out + used, size - used, "%s%s", used ? ", " : "", name);
  }
}

// Tells what everybody did to one piece of memory around a pause.
static void tell_conflict(telling_t *t, const pause_t *p) {
  const watch_t *w = t->w;
  if (t->in_lines && !(p->before != NONE && called_by_own_code(t->n, entry_at(w, p->before))) &&
      !(p->after != NONE && called_by_own_code(t->n, entry_at(w, p->after)))) return;
  if (p->before != NONE) tell_access(t, entry_at(w, p->before));
  if (p->after != NONE) tell_access(t, entry_at(w, p->after));

  // The last write is what the stopped thread will find. The rest is shown if it is short.
  uint64_t last_write = NONE;
  uint32_t total = 0, shown = 0;
  for (uint64_t i = p->from; i < p->to; i++) {
    if (!is_shown(t, p, i)) continue;
    if (writes(entry_at(w, i))) last_write = i;
    total++;
  }
  for (uint64_t i = p->from; i < p->to; i++) {
    const entry_t *e = entry_at(w, i);
    if (!is_shown(t, p, i)) continue;
    if (total <= 4 || i == last_write) {
      tell_access(t, e);
    } else if (!shown++) {
      step_t *skipped = tell(t, e->order, (step_t){.kind = STEP_SKIPPED, .thread = e->thread, .skipped = total - (last_write != NONE)});
      if (skipped) name_skipped(t, p, last_write, skipped->memory, sizeof skipped->memory);
    }
  }
}

static bool has_begun(const telling_t *t, uint32_t thread, uint64_t order, const trace_t *stack) {
  for (uint32_t i = 0; i < stack->count; i++)
    if (stack->frame[i].source == OWN_SOURCE) return true;
  return t->story->actors[thread].began < order;
}

static void find_who_ran(const watch_t *w, uint64_t from, uint64_t to, uint32_t except, step_t *s) {
  map_t seen = {0};
  for (uint32_t i = 0; i < w->change_count && w->changes[i].order < to; i++) {
    uint32_t thread = w->changes[i].choice.to;
    if (w->changes[i].order < from || thread == except || (*map_put(&seen, thread + 1ull))++) continue;
    if (s->ran_count < sizeof s->ran / sizeof *s->ran) s->ran[s->ran_count] = thread;
    s->ran_count++;
  }
  free(seen.entries);
}

// Returns whether something that others did to memory explains why this pause matters.
static bool tell_pause(telling_t *t, const change_t *stop, uint64_t end) {
  const watch_t *w = t->w;
  uint32_t thread = stop->choice.dull;
  enum why why = thread == stop->choice.from ? stop->choice.why : WHY_BLOCK;  // somebody else yields, and it is not chosen
  pause_t p = {.thread = thread, .from = entry_after(w, stop->order), .to = entry_after(w, end), .before = NONE, .after = NONE};
  step_t *s = tell(t, stop->order, (step_t){.kind = STEP_STOP, .thread = thread, .why = why, .delay = stop->delay});
  if (s) s->stack = name_stack(t->n, thread, stop->age, stop->pc, stop->back, stop->depth);
  if (s) s->not_begun = !has_begun(t, thread, stop->order, &s->stack);
  if (end != NONE && w->threads[thread].resumed > end && (s = tell(t, end, (step_t){.kind = STEP_GO, .thread = thread}))) find_who_ran(w, stop->order, end, thread, s);
  pause_t found, other;
  int remote = find_conflict(&p, t, true, true, t->decisive, &found);
  // What only libraries use for themselves explains nothing if it is known which memory made the program fail.
  if (remote == FOREIGN || (t->decisive && remote >= LIBRARY_REMOTENESS && !touches(t->decisive, &found))) return false;
  tell_conflict(t, &found);
  // It has used the decisive memory only before the pause, or only after it. The other half may be somewhere else.
  bool only_before = found.after == NONE, only_after = found.before == NONE;
  if (t->decisive && touches(t->decisive, &found) && (only_before || only_after) &&
      find_conflict(&p, t, only_after, only_before, NULL, &other) <= HEADER_REMOTENESS)
    tell_conflict(t, &other);
  return own_code(t->n, entry_at(w, found.after != NONE ? found.after : found.before));
}

// ---- the end ----

// The last call that took away the memory at an address. Null if there has been something else since.
static const system_t *find_taker(const telling_t *t, uint32_t thread, uint64_t va) {
  uint64_t from, to;
  for (uint64_t i = t->w->system_count; i-- > first_system(t->w);) {
    const system_t *c = system_at(t->w, i);
    if (process_of(t, c->thread) != process_of(t, thread) || !c->returned || error_name(c->result)) continue;
    if (syscall_replaces_memory(c->number, c->arg, c->result, &from, &to) && va >= from && va < to) return NULL;
    if (syscall_takes_memory(c->number, c->arg, &from, &to) && va >= from && va < to) return c;
  }
  return NULL;
}

// Tells which memory the thread missed when a signal ended it, and who had taken it away.
static void tell_fault(telling_t *t, uint32_t culprit) {
  enum { BUS = 7, SEGV = 11 };
  if (culprit == NOBODY) return;
  const tracked_t *c = &t->w->threads[culprit];
  int signal = (int)(t->story->actors[culprit].end_code & 0x7f);
  if ((signal != BUS && signal != SEGV) || c->in_system || !c->fault.order || c->fault.pc != c->pc) return;
  char *out = t->story->actors[culprit].fault, memory[96];
  size_t size = sizeof t->story->actors[culprit].fault;
  const char *does = c->fault.kind == ACCESS_WRITE ? "writes" : "reads";
  if (c->fault.is_jump) {
    snprintf(out, size, "it jumps to 0x%llx, where no code is", (unsigned long long)c->fault.va);
    return;
  }
  address_t address = {.thread = culprit, .age = c->age, .block = c->fault.block, .order = c->fault.order, .va = c->fault.va};
  if (address.va >= c->fault.sp && address.va < c->stack_low) {  // in the frame of the function that it has just called
    snprintf(out, size, "its stack is full");
    return;
  }
  const system_t *taker = find_taker(t, culprit, address.va);
  name_memory(t, &address, memory, sizeof memory);
  if (taker) tell_system(t, taker);
  if (address.block != NO_BLOCK && t->w->heap.blocks[address.block].freed < address.order) snprintf(out, size, "it %s %s, which is freed already", does, memory);
  else if (c->fault.mapped || (taker && taker->number == MPROTECT)) snprintf(out, size, "it %s %s, where that is not allowed", does, memory);
  else if (taker) snprintf(out, size, "it %s %s, which is not there any more", does, memory);
  else snprintf(out, size, "it %s %s, where no memory is", does, memory);
}

// ---- comparing with a run that passes ----

static uint64_t entry_key(const watch_t *w, const thread_t *threads, const entry_t *e) {
  return mix(mix(mix(threads[e->thread].name, e->access.pc), watch_place(w, e->block, e->access.va)), e->nth);
}

// Whether the two have read the same. A pointer to a heap block is the same if it is the same block: that can have
// another address in the other run, and another block can have this address there.
static bool same_value(const watch_t *w, const entry_t *a, const watch_t *v, const entry_t *b) {
  if (a->old_target == NO_BLOCK || b->old_target == NO_BLOCK) return a->access.old == b->access.old;
  return watch_place(w, a->old_target, a->access.old) == watch_place(v, b->old_target, b->access.old);
}

static uint8_t byte_of(uint64_t value, const access_t *a, uint32_t at) { return (uint8_t)(value >> 8 * (at - (a->va & 7))); }

// Who has written what `e` read: the last one that wrote the first byte in which it differs from `other`, if it does.
// Null if nobody did, or if somebody else must have changed it since.
static const entry_t *find_writer(const watch_t *w, uint64_t entry, uint64_t other) {
  const entry_t *e = entry_at(w, entry);
  uint64_t differs = e->access.old ^ other;
  uint32_t at = (uint32_t)(e->access.va & 7) + (differs ? (uint32_t)__builtin_ctzll(differs) / 8 : 0);
  for (uint64_t i = entry; i-- > first_entry(w) && at < 8;) {
    const entry_t *writer = entry_at(w, i);
    if (writer->granule != e->granule || !writes(writer) || !(bytes_of(&writer->access) >> at & 1)) continue;
    return byte_of(writer->access.value, &writer->access, at) == byte_of(e->access.old, &e->access, at) ? writer : NULL;
  }
  return NULL;
}

static uint32_t index_of(const names_t *n, uint32_t name) {
  for (uint32_t i = 0; i < n->thread_count; i++)
    if (n->threads[i].name == name) return i;
  return NOBODY;
}

// The last value that the thread which failed has read and that it would not have read in a
// run that passes: most likely what made it fail. "Here" is the same instruction, reading the same
// memory for as many times as now. A value that the thread has written itself in both runs
// only follows from another one that it read before.
static bool tell_difference(telling_t *t, const watch_t *passing, const names_t *passing_names, uint32_t culprit) {
  enum { MOST_FOLLOWING = 200 };
  const watch_t *w = t->w;
  const names_t *n = t->n;
  const entry_t *found = NULL, *other = NULL, *writer = NULL, *other_writer = NULL;
  if (culprit == NOBODY) return false;
  uint32_t self = n->threads[culprit].name, following = 0;
  map_t there = {0};       // entries of the passing run, plus one, by their key
  uint64_t base = first_entry(passing);
  for (uint64_t i = base; i < passing->entry_count; i++) {
    const entry_t *e = entry_at(passing, i);
    if (e->access.kind != ACCESS_WRITE && !e->access.by_kernel) *map_put(&there, entry_key(passing, passing_names->threads, e)) = (uint32_t)(i - base) + 1;
  }
  for (uint64_t i = w->entry_count; i-- > first_entry(w) && following < MOST_FOLLOWING;) {
    const entry_t *e = entry_at(w, i);
    if (e->thread != culprit || e->access.kind == ACCESS_WRITE || e->access.by_kernel) continue;
    const uint32_t *at = map_get(&there, entry_key(w, n->threads, e));
    if (!at || !own_code(n, e)) continue;
    const entry_t *expected = entry_at(passing, base + *at - 1);
    if (same_value(w, e, passing, expected)) continue;
    const entry_t *here = find_writer(w, i, expected->access.old), *over_there = find_writer(passing, base + *at - 1, e->access.old);
    bool follows = here && over_there && here->thread == culprit && passing_names->threads[over_there->thread].name == self;
    following += follows;
    if (follows && found) continue;
    found = e, other = expected, writer = here, other_writer = over_there;
    if (!follows) break;
  }
  free(there.entries);
  step_t *s = found ? tell_access(t, found) : NULL;
  if (!s) return false;
  s->differs = true;
  s->expected = other->access.old;
  if (other->old_target != NO_BLOCK) {
    const block_t *b = &passing->heap.blocks[other->old_target];
    s->expected_block = (piece_t){.size = b->size, .maker = index_of(n, passing_names->threads[b->maker].name), .freer = NOBODY};
    s->expected_block.made_at = name_stack(passing_names, b->maker, b->made_at.age, b->made_at.pc, b->made_at.back, b->made_at.depth);
    s->expected_offset = s->expected - b->start;
  }
  s->writer = NOBODY;
  if (other_writer) {
    s->writer = index_of(n, passing_names->threads[other_writer->thread].name);
    s->writer_stack = stack_of(passing_names, other_writer);
  }
  t->decisive = found;
  if (writer) tell_access(t, writer);
  return true;
}

// When the thread that lost the processor in this change gets it back.
static uint64_t end_of_pause(const watch_t *w, uint32_t change) {
  uint32_t thread = w->changes[change].choice.dull;
  if (w->changes[change].choice.to == thread) return w->changes[change].order;
  for (uint32_t i = change + 1; i < w->change_count; i++)
    if (w->changes[i].choice.to == thread) return w->changes[i].order;
  return NONE;
}

static bool idle_between(const watch_t *w, uint32_t thread, uint64_t from, uint64_t to) {
  if (w->entry_count > MOST_ENTRIES && entry_at(w, first_entry(w))->order > from) return false;  // that is forgotten already
  for (uint64_t i = entry_after(w, from); i < w->entry_count && entry_at(w, i)->order < to; i++)
    if (entry_at(w, i)->thread == thread) return false;
  return true;
}

static bool is_departure(const departures_t *d, const change_t *c) {
  if (c->choice.why == WHY_POINT) return true;
  return d->count && c->choice.to != c->choice.dull;
}

// A thread is called by the outermost function of the user's code: the one it was started with.
// Returns false if it never came that far.
static bool name_actor(actor_t *a, const names_t *n, uint32_t thread, const watch_t *w) {
  const tracked_t *t = &w->threads[thread];
  uint32_t depth = UINT32_MAX;
  a->began = 0;
  for (uint32_t i = 0; i < t->outer_count; i++) {
    if (t->outer[i].depth >= depth) continue;
    frame_t f = name_code(n, thread, t->outer[i].age, t->outer[i].target);
    if (f.function && !strncmp(f.function, "runtime.mstart", 14)) {  // a thread of Go runs any goroutine
      free_frame(&f);
      a->name[0] = 0;
      return true;
    }
    if (f.function && f.source == OWN_SOURCE) {
      snprintf(a->name, sizeof a->name, "%s", f.function);
      depth = t->outer[i].depth;
      a->began = t->outer[i].order;
    }
    free_frame(&f);
  }
  // It may have been inlined into the library function that starts threads. Then only the
  // stacks inside of it show the name.
  for (uint64_t i = first_entry(w); depth == UINT32_MAX && i < w->entry_count; i++) {
    const entry_t *e = entry_at(w, i);
    if (e->thread != thread) continue;
    trace_t s = stack_of(n, e);
    for (uint32_t k = 0; k < s.count; k++) {
      if (s.frame[k].source != OWN_SOURCE || !s.frame[k].function) continue;
      snprintf(a->name, sizeof a->name, "%s", s.frame[k].function);
      depth = 0;
    }
    free_trace(&s);
  }
  return depth != UINT32_MAX;
}

// The end of one thread, by a signal or by exit(), ends all threads of its process. The first
// one to go is the one that caused it.
static uint32_t find_culprit(const names_t *n, int64_t exit_code) {
  uint32_t culprit = NOBODY;
  for (uint32_t i = n->older; i < n->thread_count; i++) {
    const thread_t *t = &n->threads[i];
    if (t->process != n->threads[n->older].process || !t->ended || t->end_code != exit_code) continue;
    if (culprit == NOBODY || t->ended < n->threads[culprit].ended) culprit = i;
  }
  return culprit;
}

// In a program of several processes it is mostly another one that fails first, and the first one only reports it.
static uint32_t find_origin(const names_t *n, const names_t *passing) {
  enum { SIG_HUP = 1, SIG_INT = 2, SIG_KILL = 9, SIG_TERM = 15 };  // with these, others end a process
  uint32_t origin = NOBODY;
  for (uint32_t i = n->older; i < n->thread_count; i++) {
    const thread_t *t = &n->threads[i];
    if (t->process == n->threads[n->older].process || !t->ended || !(t->end_code & 0xff7f)) continue;
    int signal = (int)(t->end_code & 0x7f);
    if (signal == SIG_HUP || signal == SIG_INT || signal == SIG_KILL || signal == SIG_TERM) continue;
    uint32_t there = index_of(passing, t->name);
    if (there != NOBODY && passing->threads[there].ended && passing->threads[there].end_code == t->end_code) continue;
    if (origin == NOBODY || t->ended < n->threads[origin].ended) origin = i;
  }
  return origin;
}

static void introduce(story_t *story, machine_t *m, const names_t *n, const watch_t *w, const names_t *passing_names, const watch_t *passing) {
  story->actors = calloc(n->thread_count + 1, sizeof *story->actors);
  if (!story->actors) abort();
  story->actor_count = n->thread_count;
  uint32_t older = n->thread_count - n->older;  // those get their numbers after the threads of the test
  for (uint32_t i = 0; i < n->thread_count; i++) {
    const thread_t *t = &n->threads[i];
    actor_t *a = &story->actors[i];
    *a = (actor_t){.pid = t->pid, .process = t->process, .end_code = t->end_code, .alive = !t->ended};
    if (t->system || t->gone) continue;
    a->number = i < n->older ? ++older : i - n->older + 1;
    uint64_t back[MAX_FRAMES];
    a->in_system = w->threads[i].in_system;
    uint8_t depth = watch_calls(&w->threads[i], back, MAX_FRAMES);
    a->stack = name_stack(n, i, w->threads[i].age, w->threads[i].pc, back, depth);
    if (!name_actor(a, n, i, w)) {
      uint32_t there = index_of(passing_names, t->name);
      if (there == NOBODY || !name_actor(a, passing_names, there, passing)) snprintf(a->name, sizeof a->name, "%s", w->threads[i].comm);
      else a->began = NEVER;
      if (!a->name[0]) cpu_read_physical(&m->cpu, t->comm, a->name, 16);  // it never ran
    }
    if (i == n->older) snprintf(a->name, sizeof a->name, "main");
  }
}

// A thread that should have written what a run that passes reads may not even have begun.
static void tell_late_writer(telling_t *t, const change_t *change) {
  bool late = false;
  for (uint32_t i = 0; i < t->story->step_count; i++) late |= t->story->steps[i].differs && t->story->steps[i].writer == change->choice.next;
  if (change->passes_over && late) tell(t, change->order, (step_t){.kind = STEP_STOP, .thread = change->choice.next, .why = WHY_BLOCK});
}

// Tells of every place where the schedule departs from the default order.
static void tell_departures(telling_t *t, const departures_t *departures, bool differs) {
  const watch_t *w = t->w;
  for (uint32_t i = 0; i < w->change_count; i++) {
    if (!is_departure(departures, &w->changes[i])) continue;
    uint32_t stop = i;
    uint64_t end = NONE;
    for (;;) {
      end = end_of_pause(w, i);
      // A thread that is stopped again before it could do anything was stopped only once.
      uint32_t next = i + 1;
      while (next < w->change_count && !is_departure(departures, &w->changes[next])) next++;
      if (end == NONE || next == w->change_count || w->changes[next].choice.dull != w->changes[stop].choice.dull) break;
      if (!idle_between(w, w->changes[stop].choice.dull, end, w->changes[next].order)) break;
      i = next;
    }
    if (!tell_pause(t, &w->changes[stop], end)) tell_systems(t, w->changes[stop].choice.dull, w->changes[stop].order, end, differs);
    tell_late_writer(t, &w->changes[stop]);
  }
  for (uint32_t i = 1; i < t->story->step_count; i++) {
    step_t *s = &t->story->steps[i];
    s->says_who_ran = s->kind == STEP_GO && s[-1].kind == STEP_STOP && s[-1].thread == s->thread;
  }
}

// ---- the lines of Python ----

typedef struct {
  moments_t moments;       // those of the steps
  story_t *story;
  const names_t *names;
} reading_t;

static void read_step(moments_t *at, const watch_t *w, machine_t *m, uint32_t index) {
  reading_t *r = (reading_t *)at;
  step_t *s = &r->story->steps[index];
  if (s->kind == STEP_GO || s->kind == STEP_SKIPPED) return;
  s->script = python_frame(&m->cpu, r->names, s->thread, w->threads[s->thread].age, w->threads[s->thread].space);
}

// Reading at every event would slow everything down. Schedules repeat exactly, so once it is known
// what to tell, another run reads just those moments, and where everyone stands at its end.
static void read_scripts(box_t *b, const departures_t *departures, watch_t *w, const telling_t *t) {
  story_t *story = t->story;
  reading_t r = {.moments = {.orders = t->orders, .count = story->step_count, .reached = read_step}, .story = story, .names = t->n};
  uint64_t order = w->order;
  watch_again(b, departures, w, &r.moments);
  if (w->order != order || machine_hash(b->m) != story->state) {
    fprintf(stderr, "heisenbox: the run for the Python lines did not repeat; this is a bug in heisenbox\n");
    for (uint32_t i = 0; i < story->step_count; i++) free_script(&story->steps[i].script);
    return;
  }
  for (uint32_t i = 0; i < story->actor_count; i++) {
    actor_t *a = &story->actors[i];
    if (a->alive && a->number) a->script = python_frame(&b->m->cpu, t->n, i, w->threads[i].age, w->threads[i].space);
  }
}

// Threads of Python change places wherever the interpreter hands on its global lock, which no departure tells. So the
// story also shows the lines that ran near the departures, near the places where a thread goes another way than in a
// run that passes, and at the end.
typedef struct {
  bool shown;
  bool is_last;            // the program ends there, or its thread waits there for ever
  uint64_t expected;       // the line of the passing run with which this thread goes on there, plus one; 0 if it is the same
} row_t;

enum { MOST_ROWS = 48, SMALL_GAP = 2, MOST_SCRIPTS = 16, LONGEST_SOURCE = 200 };

static bool same_line(const python_trace_t *p, const python_line_t *a, const python_trace_t *q, const python_line_t *b) {
  const python_code_t *x = &p->codes[a->code], *y = &q->codes[b->code];
  return a->line == b->line && !strcmp(x->function, y->function) && !strcmp(x->file, y->file);
}

static uint64_t next_line_of(const python_trace_t *p, uint32_t thread, uint64_t from) {
  while (from < p->line_count && python_line_at(p, from)->thread != thread) from++;
  return from;
}

// Marks for every thread the last line that it has in common with the run that passes.
static void compare_lines(const telling_t *t, const watch_t *passing, const names_t *passing_names, row_t *rows) {
  const python_trace_t *here = &t->w->python, *there = &passing->python;
  if (!there->runners || here->line_count > MOST_PYTHON_LINES || there->line_count > MOST_PYTHON_LINES) return;
  struct { uint64_t next, last; uint32_t thread; bool begun, over; } *at = calloc(t->n->thread_count + 1, sizeof *at);
  if (!at) abort();
  for (uint64_t i = 0; i < here->line_count; i++) {
    const python_line_t *line = python_line_at(here, i);
    uint32_t self = line->thread;
    if (at[self].over) continue;
    if (!at[self].begun) at[self].thread = index_of(passing_names, t->n->threads[self].name);
    uint64_t next = at[self].thread == NOBODY ? there->line_count : next_line_of(there, at[self].thread, at[self].next);
    if (next < there->line_count && same_line(here, line, there, python_line_at(there, next))) {
      at[self].begun = true;
      at[self].last = i;
      at[self].next = next + 1;
      continue;
    }
    at[self].over = true;
    if (at[self].begun && next < there->line_count) rows[at[self].last].expected = next + 1;
  }
  free(at);
}

static void find_last_lines(const telling_t *t, row_t *rows) {
  const python_trace_t *p = &t->w->python;
  uint64_t first = python_first_line(p);
  bool *seen = calloc(t->n->thread_count + 1, sizeof *seen);
  if (!seen) abort();
  for (uint64_t i = p->line_count; i-- > first;) {
    uint32_t thread = python_line_at(p, i)->thread;
    rows[i - first].is_last = i + 1 == p->line_count || (t->w->hangs && t->story->actors[thread].alive && !seen[thread]);
    seen[thread] = true;
  }
  free(seen);
}

static uint64_t line_after(const python_trace_t *p, uint64_t order) {
  uint64_t low = python_first_line(p), high = p->line_count;
  while (low < high) {
    uint64_t mid = (low + high) / 2;
    if (python_line_at(p, mid)->order < order) low = mid + 1;
    else high = mid;
  }
  return low;
}

static void show_near(const python_trace_t *p, row_t *rows, uint64_t line, uint64_t reach) {
  if (line >= p->line_count) return;
  uint64_t first = python_first_line(p);
  for (uint64_t i = line > first + reach ? line - reach : first; i < p->line_count && i <= line + reach; i++) rows[i - first].shown = true;
}

// Shows as much around the interesting places as there is room for.
static void choose_lines(const telling_t *t, const departures_t *departures, row_t *rows) {
  const watch_t *w = t->w;
  const python_trace_t *p = &w->python;
  uint64_t first = python_first_line(p), count = p->line_count - first;
  for (uint64_t reach = MOST_ROWS + 1, shown = UINT64_MAX; shown > MOST_ROWS && reach-- > 0;) {
    for (uint64_t i = 0; i < count; i++) rows[i].shown = false;
    for (uint32_t i = 0; i < w->change_count; i++) {
      if (!is_departure(departures, &w->changes[i])) continue;
      uint64_t end = end_of_pause(w, i);
      show_near(p, rows, line_after(p, w->changes[i].order), reach);
      if (end != NONE) show_near(p, rows, line_after(p, end), reach);
    }
    for (uint64_t i = 0; i < count; i++)
      if (rows[i].expected || rows[i].is_last) show_near(p, rows, first + i, reach);
    shown = 0;
    for (uint64_t i = 0; i < count; i++) shown += rows[i].shown;
  }
}

static script_t script_of(const python_trace_t *p, const python_line_t *line) {
  const python_code_t *c = &p->codes[line->code];
  return (script_t){.file = copy_text(c->file), .function = copy_text(c->function), .line = line->line};
}

// Null if the text has no such line, or nothing is there.
static char *source_line(const text_t *text, int number) {
  const char *from = text->data, *end = text->data + text->len;
  for (; from && number > 1; number--) from = memchr(from, '\n', (size_t)(end - from)), from = from ? from + 1 : NULL;
  while (from && from < end && (*from == ' ' || *from == '\t')) from++;
  size_t length = 0;
  while (from && from + length < end && from[length] != '\n' && from[length] != '\r' && length < LONGEST_SOURCE) length++;
  while (length && length == LONGEST_SOURCE && (from[length] & 0xc0) == 0x80) length--;  // no half characters
  if (!length) return NULL;
  char *line = strndup(from, length);
  if (!line) abort();
  for (char *c = line; *c; c++)
    if ((unsigned char)*c < 0x20 || *c == 0x7f) *c = ' ';
  return line;
}

typedef struct {
  struct { char *path; text_t text; } list[MOST_SCRIPTS];
  uint32_t count;
} scripts_t;

static char *find_source(scripts_t *s, box_t *b, const script_t *script) {
  uint32_t i = 0;
  while (i < s->count && strcmp(s->list[i].path, script->file)) i++;
  if (i == MOST_SCRIPTS) return NULL;
  if (i == s->count) s->list[s->count++].text = *script->file == '/' ? fetch_file(b, script->file) : (text_t){0}, s->list[i].path = copy_text(script->file);
  return s->list[i].text.data ? source_line(&s->list[i].text, script->line) : NULL;
}

// A line begins before everything else that has its number.
static step_t *tell_line(telling_t *t, uint64_t order, step_t step) {
  const story_t *s = t->story;
  uint32_t at = s->step_count;
  while (at && (t->orders[at - 1] > order || (t->orders[at - 1] == order && s->steps[at - 1].kind != STEP_LINE && s->steps[at - 1].kind != STEP_LINES_SKIPPED))) at--;
  return insert_step(t, at, order, step);
}

static void tell_lines(telling_t *t, box_t *b, const departures_t *departures, const watch_t *passing, const names_t *passing_names) {
  const python_trace_t *p = &t->w->python;
  uint64_t first = python_first_line(p), count = p->line_count - first;
  scripts_t scripts = {0};
  row_t *rows = calloc(count + 1, sizeof *rows);
  if (!rows) abort();
  compare_lines(t, passing, passing_names, rows);
  find_last_lines(t, rows);
  choose_lines(t, departures, rows);
  uint64_t at = 0;
  while (at < count && !rows[at].shown) at++;
  for (uint64_t gap = 0; at < count; at++) {
    const python_line_t *line = python_line_at(p, first + at);
    if (!rows[at].shown) {
      gap++;
      continue;
    }
    if (gap > SMALL_GAP) tell_line(t, line->order, (step_t){.kind = STEP_LINES_SKIPPED, .thread = line->thread, .skipped = (uint32_t)gap});
    for (uint64_t i = gap > SMALL_GAP ? at : at - gap; i <= at; i++) {
      line = python_line_at(p, first + i);
      step_t step = {.kind = STEP_LINE, .thread = line->thread, .script = script_of(p, line)};
      if (rows[i].expected) step.goes_on = script_of(&passing->python, python_line_at(&passing->python, rows[i].expected - 1));
      step.source = find_source(&scripts, b, &step.script);
      tell_line(t, line->order, step);
    }
    gap = 0;
  }
  for (uint32_t i = 0; i < scripts.count; i++) free(scripts.list[i].path), free(scripts.list[i].text.data);
  free(rows);
}

// Runs the schedule under observation. A run that hangs goes on for long, and most of that shows nothing new:
// after the last departure it is watched for twice as long as the program usually takes.
static outcome_t watch_failure(box_t *b, const departures_t *departures, uint64_t usual, watch_t *w) {
  enum { MORE = 32000000 };
  outcome_t outcome = box_run(b, &(plan_t){.list = departures->list, .count = departures->count});
  w->hangs = outcome.reason != STOP_EXIT;
  w->last_departure = b->m->schedule.departed_at;
  if (outcome.reason == STOP_LIMIT || outcome.reason == STOP_LATE) {
    uint64_t enough = usual ? b->m->schedule.departed_at - b->start_count + 2 * usual + MORE : outcome.instructions / 8 + MORE;
    if (enough < b->instruction_limit) b->instruction_limit = enough;
  }
  watch(b, departures, w);
  return outcome;
}

story_t *explain(box_t *b, const departures_t *departures) {
  files_t files = {0};
  watch_t passing = {.files = &files};
  names_t passing_names = {.files = &files};
  bool passes = false;
  uint64_t usual = 0;
  if (departures->count) {  // otherwise it would be the same run
    outcome_t normal = watch(b, &(departures_t){0}, &passing);
    passes = !outcome_fails(&normal);
    if (passes) usual = normal.instructions;
    passing_names = names_of(b->m, &files);
  }

  map_t also = {0};
  for (uint64_t i = first_entry(&passing); i < passing.entry_count; i++) *map_put(&also, entry_at(&passing, i)->access.pc) = 1;
  watch_t w = {.also = &also, .files = &files};
  story_t *story = calloc(1, sizeof *story);
  if (!story) abort();
  story->outcome = watch_failure(b, departures, usual, &w);
  story->state = machine_hash(b->m);
  text_append(&story->output, b->m->text[TEXT_OUTPUT].data, b->m->text[TEXT_OUTPUT].len);
  names_t n = names_of(b->m, &files);

  story->culprit = story->outcome.reason == STOP_EXIT ? find_culprit(&n, story->outcome.exit_code) : NOBODY;
  story->origin = find_origin(&n, &passing_names);
  introduce(story, b->m, &n, &w, &passing_names, &passing);
  telling_t telling = {.w = &w, .n = &n, .story = story, .in_lines = w.python.line_count};
  bool differs = passes && (tell_difference(&telling, &passing, &passing_names, story->origin) ||
                            tell_difference(&telling, &passing, &passing_names, story->culprit));
  tell_departures(&telling, departures, differs);
  tell_fault(&telling, story->origin);
  tell_fault(&telling, story->culprit);
  story->scripted = python_present(&files);
  if (story->scripted) {
    read_scripts(b, departures, &w, &telling);
    tell_lines(&telling, b, departures, &passing, &passing_names);
  }

  free(telling.orders), free(also.entries);
  watch_free(&w), watch_free(&passing);
  names_free(&n), names_free(&passing_names);
  files_free(&files);
  return story;
}

void story_free(story_t *s) {
  for (uint32_t i = 0; i < s->step_count; i++)
    free_trace(&s->steps[i].stack), free_trace(&s->steps[i].writer_stack), free_trace(&s->steps[i].expected_block.made_at), free_script(&s->steps[i].script),
        free_script(&s->steps[i].goes_on), free(s->steps[i].source);
  for (uint32_t i = 0; i < s->actor_count; i++) free_trace(&s->actors[i].stack), free_script(&s->actors[i].script);
  for (uint32_t i = 0; i < s->piece_count; i++) free_trace(&s->pieces[i].made_at), free_trace(&s->pieces[i].freed_at);
  free(s->steps), free(s->actors), free(s->output.data), free(s);
}
