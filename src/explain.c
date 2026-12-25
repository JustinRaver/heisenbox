#include "explain.h"

#include <stdlib.h>
#include <string.h>

#include "syscalls.h"
#include "watch.h"

typedef struct {
  const watch_t *w;
  const names_t *n;
  story_t *story;
  const block_t *block_of[MOST_PIECES];  // the pieces of the story
  uint64_t *orders;        // of the steps of the story
  uint32_t cap;
} telling_t;

// ---- names of memory ----

static int32_t process_of(const telling_t *t, uint32_t thread) { return t->n->threads[thread].process; }

static bool name_block(telling_t *t, uint32_t thread, uint64_t va, uint64_t order, char *out, size_t size) {
  const block_t *b = heap_find(&t->w->heap, process_of(t, thread), va, order);
  story_t *s = t->story;
  uint32_t i = 0;
  if (!b) return false;
  while (i < s->piece_count && t->block_of[i] != b) i++;
  if (i == MOST_PIECES) return false;
  if (i == s->piece_count) {
    t->block_of[s->piece_count++] = b;
    s->pieces[i] = (piece_t){.size = b->size, .maker = b->maker, .freer = NOBODY};
    s->pieces[i].made_at = name_stack(t->n, b->maker, b->made_at.pc, b->made_at.back, b->made_at.depth);
    if (b->freed != NEVER) {
      s->pieces[i].freer = b->freer;
      s->pieces[i].freed_at = name_stack(t->n, b->freer, b->freed_at.pc, b->freed_at.back, b->freed_at.depth);
    }
  }
  uint64_t offset = va - b->start;
  if (offset) snprintf(out, size, "block %c+%llu", 'A' + (int)i, (unsigned long long)offset);
  else snprintf(out, size, "block %c", 'A' + (int)i);
  return true;
}

// A file that the program has mapped and shares with others. What the program asked of the
// kernel tells whether the file is still there.
static bool name_shared_file(const telling_t *t, const entry_t *e, char *out, size_t size) {
  enum { MUNMAP = 215, MMAP = 222, MAP_SHARED = 1, MAP_ANONYMOUS = 0x20 };
  uint64_t va = e->access.va, start = 0;
  for (uint64_t i = first_system(t->w); i < t->w->system_count; i++) {
    const system_t *c = system_at(t->w, i);
    if (c->order > e->order) break;
    if (process_of(t, c->thread) != process_of(t, e->thread)) continue;
    if (c->number == MUNMAP && va - c->arg[0] < c->arg[1]) start = 0;
    if (c->number == MMAP && va - c->result < c->arg[1]) start = (c->arg[3] & (MAP_SHARED | MAP_ANONYMOUS)) == MAP_SHARED ? c->result : 0;
  }
  for (uint32_t i = t->n->mapping_count; start && i-- > 0;) {
    const mapping_t *a = &t->n->mappings[i];
    if (a->process != process_of(t, e->thread) || a->path == NO_PATH || a->start != start) continue;
    const char *path = t->n->files->list[a->path].path, *slash = strrchr(path, '/');
    snprintf(out, size, "%s+%llu", slash ? slash + 1 : path, (unsigned long long)(va - start + a->offset));
    return true;
  }
  return false;
}

static bool name_stack_memory(const telling_t *t, const entry_t *e, char *out, size_t size) {
  uint64_t va = e->access.va;
  for (uint32_t i = 0; i < t->n->thread_count; i++) {
    const tracked_t *owner = &t->w->threads[i];
    if (process_of(t, i) != process_of(t, e->thread) || va < owner->stack_low || va > owner->stack_high) continue;
    if (i == e->thread) snprintf(out, size, "0x%llx on its own stack", (unsigned long long)va);
    else snprintf(out, size, "0x%llx on the stack of thread %u", (unsigned long long)va, t->story->actors[i].number);
    return true;
  }
  return false;
}

static void name_memory(telling_t *t, const entry_t *e, char *out, size_t size) {
  if (name_variable(t->n, e->thread, e->access.va, out, size) || name_block(t, e->thread, e->access.va, e->order, out, size) ||
      name_shared_file(t, e, out, size) || name_stack_memory(t, e, out, size))
    return;
  snprintf(out, size, "0x%llx", (unsigned long long)e->access.va);
}

static void name_target(telling_t *t, const entry_t *e, uint64_t value, char *out, size_t size) {
  bool address = e->access.size == 8 && value % 8 == 0;
  if (!address || (!name_variable(t->n, e->thread, value, out, size) && !name_block(t, e->thread, value, e->order, out, size))) *out = 0;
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
  uint32_t granule;
} pause_t;
#define NONE UINT64_MAX

enum { NEARBY = 400 };     // how many of its own entries to look at on either side

// Memory that the user's own code reads and writes matters more than what a library does with
// it, and the inside of a lock matters least.
static int remoteness(const names_t *n, const entry_t *e, bool atomic) {
  return own_code(n, e->thread, e->access.pc) ? 0 : atomic ? 300 : 200;
}

// What did others do to memory that the stopped thread used just before or right after? The
// closest such piece of memory is the one the bug is about.
static bool find_conflict(const watch_t *w, const names_t *n, pause_t *p) {
  enum { TOUCHED = 1, WRITTEN = 2, BY_ATOMIC = 4 };
  map_t others = {0};
  int best = 1000000;
  for (uint64_t i = p->from; i < p->to; i++) {
    const entry_t *e = entry_at(w, i);
    if (e->thread == p->thread) continue;
    bool atomic = e->access.kind == ACCESS_ATOMIC || e->access.kind == ACCESS_ATOMIC_READ;
    *map_put(&others, (uint64_t)e->granule + 1) |= TOUCHED | (writes(e) ? WRITTEN : 0) | (atomic ? BY_ATOMIC : 0);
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
      if (!seen || !((*seen & WRITTEN) || writes(e))) continue;
      uint64_t twin = NONE;  // the same memory on the other side
      const uint64_t *far = side ? after : before;
      int distance = 0;
      for (int j = 0; j < (side ? after_count : before_count) && twin == NONE; j++)
        if (entry_at(w, far[j])->granule == e->granule) twin = far[j], distance = j;
      int score = 4 * k + (twin == NONE ? 60 : distance) + (side ? 40 : 0);
      if (score >= best || (score += remoteness(n, e, *seen & BY_ATOMIC)) >= best) continue;
      best = score;
      p->granule = e->granule;
      p->after = side ? twin : near[k];
      p->before = side ? near[k] : twin;
    }
  }
  free(others.entries);
  return best < 1000000;
}

static step_t *tell(telling_t *t, uint64_t order, step_t step) {
  story_t *s = t->story;
  uint32_t at = s->step_count;
  while (at && t->orders[at - 1] > order) at--;
  if (at && t->orders[at - 1] == order && step.kind == STEP_STOP && s->steps[at - 1].kind == STEP_GO) at--;  // one stops, then another goes on
  if (at && t->orders[at - 1] == order && s->steps[at - 1].kind == step.kind) return NULL;  // told already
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

static step_t *tell_access(telling_t *t, const entry_t *e) {
  step_t step = {.kind = STEP_ACCESS, .thread = e->thread, .access = e->access.kind, .size = e->access.size,
                 .address = e->access.va, .value = e->access.value, .old = e->access.old};
  step_t *s = tell(t, e->order, step);
  if (!s) return NULL;
  name_memory(t, e, s->memory, sizeof s->memory);
  name_target(t, e, s->value, s->target, sizeof s->target);
  if (s->old != s->value) name_target(t, e, s->old, s->old_target, sizeof s->old_target);
  s->stack = name_stack(t->n, e->thread, e->access.pc, e->back, e->depth);
  const block_t *b = heap_find(&t->w->heap, process_of(t, e->thread), e->access.va, e->order);
  s->after_free = b && b->freed < e->order && !e->by_allocator;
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
  if (info.path >= 0) snprintf(argument, sizeof argument, "\"%s\"", c->path);
  else if (info.fd >= 0) snprintf(argument, sizeof argument, "%d", (int)c->arg[info.fd]);
  const char *error = error_name(c->result);
  if (c->returned && error) snprintf(result, sizeof result, " = -1 %s", error);
  else if (c->returned) snprintf(result, sizeof result, " = %lld", (long long)c->result);
  if (info.name) snprintf(s->call, sizeof s->call, "%s(%s)%s", info.name, argument, result);
  else snprintf(s->call, sizeof s->call, "system call %llu%s", (unsigned long long)c->number, result);
  s->stack = name_stack(t->n, c->thread, c->pc, c->back, c->depth);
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

static uint32_t loser(const change_t *c) { return c->choice.why == WHY_BLOCK ? c->choice.dull : c->choice.from; }

// Returns whether something that others did to memory explains why this pause matters.
static bool tell_pause(telling_t *t, const change_t *stop, uint64_t end) {
  const watch_t *w = t->w;
  uint32_t thread = loser(stop);
  pause_t p = {.thread = thread, .from = entry_after(w, stop->order), .to = entry_after(w, end), .before = NONE, .after = NONE};
  step_t *s = tell(t, stop->order, (step_t){.kind = STEP_STOP, .thread = thread, .why = stop->choice.why, .delay = stop->delay});
  if (s) s->stack = name_stack(t->n, thread, stop->pc, stop->back, stop->depth);
  if (end != NONE && w->threads[thread].resumed > end) tell(t, end, (step_t){.kind = STEP_GO, .thread = thread});
  if (!find_conflict(w, t->n, &p)) return false;
  if (p.before != NONE) tell_access(t, entry_at(w, p.before));
  if (p.after != NONE) tell_access(t, entry_at(w, p.after));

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
      tell_access(t, e);
    } else if (!shown++) {
      step_t *skipped = tell(t, e->order, (step_t){.kind = STEP_SKIPPED, .thread = e->thread, .skipped = total - (last_write != NONE)});
      if (skipped) name_memory(t, e, skipped->memory, sizeof skipped->memory);
    }
  }
  return own_code(t->n, thread, entry_at(w, p.after != NONE ? p.after : p.before)->access.pc);
}

// ---- comparing with a run that passes ----

static uint64_t entry_key(const thread_t *threads, const entry_t *e) {
  return mix(mix(threads[e->thread].name, e->access.pc), e->nth);
}

// The last value that the thread which failed has read and that it would not have read in a
// run that passes: most likely what made it fail.
static bool tell_difference(telling_t *t, const watch_t *passing, const names_t *passing_names, uint32_t culprit) {
  const watch_t *w = t->w;
  const names_t *n = t->n;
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
    if (!at || !own_code(n, e->thread, e->access.pc)) continue;
    const entry_t *other = entry_at(passing, base + *at - 1);
    if (other->access.old == e->access.old) continue;
    step_t *s = tell_access(t, e);
    for (uint32_t k = 0; !s && k < t->story->step_count; k++)
      if (t->orders[k] == e->order && t->story->steps[k].kind == STEP_ACCESS) s = &t->story->steps[k];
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

// A thread is called by the outermost function of the user's code: the one it was started with.
// Returns false if it never came that far.
static bool name_actor(actor_t *a, const names_t *n, uint32_t thread, const watch_t *w) {
  const tracked_t *t = &w->threads[thread];
  uint32_t depth = UINT32_MAX;
  for (uint32_t i = 0; i < t->outer_count; i++) {
    if (t->outer[i].depth >= depth) continue;
    frame_t f = name_code(n, thread, t->outer[i].target);
    if (f.function && !strncmp(f.function, "runtime.mstart", 14)) {  // a thread of Go runs any goroutine
      free_frame(&f);
      a->name[0] = 0;
      return true;
    }
    if (f.function && f.file && !f.library) {
      snprintf(a->name, sizeof a->name, "%s", f.function);
      depth = t->outer[i].depth;
    }
    free_frame(&f);
  }
  // It may have been inlined into the library function that starts threads. Then only the
  // stacks inside of it show the name.
  for (uint64_t i = first_entry(w); depth == UINT32_MAX && i < w->entry_count; i++) {
    const entry_t *e = entry_at(w, i);
    if (e->thread != thread) continue;
    trace_t s = name_stack(n, thread, e->access.pc, e->back, e->depth);
    for (uint32_t k = 0; k < s.count; k++) {
      if (!s.frame[k].file || s.frame[k].library || !s.frame[k].function) continue;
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

static uint32_t index_of(const names_t *n, uint32_t name) {
  for (uint32_t i = 0; i < n->thread_count; i++)
    if (n->threads[i].name == name) return i;
  return NOBODY;
}

static void introduce(story_t *story, machine_t *m, const names_t *n, const watch_t *w, const names_t *passing_names, const watch_t *passing) {
  story->actors = calloc(n->thread_count + 1, sizeof *story->actors);
  if (!story->actors) abort();
  story->actor_count = n->thread_count;
  uint32_t older = n->thread_count - n->older;  // those get their numbers after the threads of the test
  for (uint32_t i = 0; i < n->thread_count; i++) {
    const thread_t *t = &n->threads[i];
    actor_t *a = &story->actors[i];
    *a = (actor_t){.pid = t->pid, .process = t->process, .alive = !t->ended};
    if (t->system || t->gone) continue;
    a->number = i < n->older ? ++older : i - n->older + 1;
    uint64_t back[MAX_FRAMES], pc = t->ended ? t->end_pc : w->threads[i].pc;
    a->in_system = w->threads[i].in_system;
    a->signal = t->ended ? (int)(t->end_code & 0x7f) : 0;
    uint8_t depth = watch_calls(&w->threads[i], back, MAX_FRAMES);
    a->stack = name_stack(n, i, pc, back, depth);
    if (i == n->older) {
      snprintf(a->name, sizeof a->name, "main");
    } else if (!name_actor(a, n, i, w)) {
      uint32_t there = index_of(passing_names, t->name);
      if (there == NOBODY || !name_actor(a, passing_names, there, passing))
        snprintf(a->name, sizeof a->name, "%s", w->threads[i].comm);
      if (!a->name[0]) cpu_read_physical(&m->cpu, t->comm, a->name, 16);  // it never ran
    }
  }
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
      if (end == NONE || next == w->change_count || loser(&w->changes[next]) != loser(&w->changes[stop])) break;
      if (!idle_between(w, loser(&w->changes[stop]), end, w->changes[next].order)) break;
      i = next;
    }
    if (!tell_pause(t, &w->changes[stop], end)) tell_systems(t, loser(&w->changes[stop]), w->changes[stop].order, end, differs);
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
  s->script = python_frame(&m->cpu, r->names, s->thread, w->threads[s->thread].space);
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
    if (a->alive && a->number) a->script = python_frame(&b->m->cpu, t->n, i, w->threads[i].space);
  }
}

story_t *explain(box_t *b, const departures_t *departures) {
  files_t files = {0};
  watch_t passing = {0};
  outcome_t normal = watch(b, &(departures_t){0}, &passing);
  names_t passing_names = names_of(b->m, &files);
  files_read(&files, b);

  map_t also = {0};
  for (uint64_t i = first_entry(&passing); i < passing.entry_count; i++) *map_put(&also, entry_at(&passing, i)->access.pc) = 1;
  watch_t w = {.also = &also, .files = &files};
  story_t *story = calloc(1, sizeof *story);
  if (!story) abort();
  story->outcome = watch(b, departures, &w);
  story->state = machine_hash(b->m);
  story->output = copy_text(b->m->text[TEXT_OUTPUT].data ? b->m->text[TEXT_OUTPUT].data : "");
  names_t n = names_of(b->m, &files);
  files_read(&files, b);

  story->culprit = story->outcome.reason == STOP_EXIT ? find_culprit(&n, story->outcome.exit_code) : NOBODY;
  introduce(story, b->m, &n, &w, &passing_names, &passing);
  telling_t telling = {.w = &w, .n = &n, .story = story};
  bool differs = story->culprit != NOBODY && !outcome_fails(&normal) && tell_difference(&telling, &passing, &passing_names, story->culprit);
  tell_departures(&telling, departures, differs);
  story->scripted = python_present(&files);
  if (story->scripted) read_scripts(b, departures, &w, &telling);

  free(telling.orders), free(also.entries);
  watch_free(&w), watch_free(&passing);
  names_free(&n), names_free(&passing_names);
  files_free(&files);
  return story;
}

void story_free(story_t *s) {
  for (uint32_t i = 0; i < s->step_count; i++)
    free_trace(&s->steps[i].stack), free_trace(&s->steps[i].writer_stack), free_script(&s->steps[i].script);
  for (uint32_t i = 0; i < s->actor_count; i++) free_trace(&s->actors[i].stack), free_script(&s->actors[i].script);
  for (uint32_t i = 0; i < s->piece_count; i++) free_trace(&s->pieces[i].made_at), free_trace(&s->pieces[i].freed_at);
  free(s->steps), free(s->actors), free(s->output), free(s);
}
