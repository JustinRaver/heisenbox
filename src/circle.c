#include "circle.h"

#include "fp.h"
#include "syscalls.h"

#define PIECE 1000000ull     // instructions between two looks at the result, and a tick of the guest's clock
#define FIRST_PIECES 4       // by then a thread that waits in a loop has been round at least once
#define PIECES_PER_TURN 3    // a thread that does not give way keeps the processor for three ticks
#define SETTLED 10           // so many pieces without a change: whatever the kernel still had to do is done
#define OF_SEVERAL UINT32_MAX

typedef struct {
  uint64_t own;              // hash of all changes that it has made to memory so far
  uint64_t place, state;     // a moment to which it may come back
  uint64_t version;          // of everything shared at that moment, 0 if there is no such moment
  uint64_t steps, most;      // since then, and how many until a later moment takes its place
  uint64_t round;            // the version in which it has come back
  uint64_t call;             // the number of its system call
  bool moved;                // it has executed something since it was resumed at that moment
} walker_t;

enum { NO_CALL = 1 << 20, UNKNOWN_CALL };
enum moment { IN_ACCESS, IN_CALL, RESUMED };

typedef struct {
  observer_t observer;
  observer_t *inner;         // sees everything as well, or null
  walker_t *walkers;
  uint64_t task;             // the thread that was asked for last, and its index
  uint32_t thread;
  map_t owners;              // changed words of memory to the thread, plus one, that alone uses them; or OF_SEVERAL
  uint64_t version;          // changes with everything that a thread could notice of others, or of the kernel
  uint32_t round;            // how many threads have come back in this version
  bool ever;                 // one has come back at all
  uint64_t clock_reads;
  walker_t *resumed;         // whoever was resumed last, and the number of stretches then
  uint64_t stretches;
  uint64_t page, space, frame;  // the last translation of an address
} circle_t;

static void something_changed(circle_t *c) {
  c->version++;
  c->round = 0;
}

// The thread that runs, or on whose behalf the kernel does. Null if it is not part of the test.
static walker_t *walker(circle_t *c, machine_t *m) {
  uint64_t task = m->cpu.prv == PRV_U ? m->cpu.sscratch : m->cpu.x[4];
  if (task != c->task) {
    const thread_t *t = schedule_find(&m->schedule, task);
    c->task = task;
    c->thread = t && !t->system ? (uint32_t)(t - m->schedule.threads) : NOBODY;
  }
  return c->thread == NOBODY ? NULL : &c->walkers[c->thread];
}

// ---- the state of a thread ----

static uint64_t state_of(cpu_t *cpu, const walker_t *t) {
  uint64_t h = mix(t->own, (uint64_t)fp_read_flags(cpu) << 3 | cpu->frm);
  for (int i = 1; i < 32; i++) h = mix(h, cpu->x[i]);
  for (int i = 0; i < 32; i++) h = mix(h, cpu->f[i]);
  return h;
}

// Is the thread where it has been before? It is compared with one earlier moment only, which is
// replaced after 1, 2, 4, 8 ... steps (Brent, 1980): a circle of any length is found in the end.
static void step(circle_t *c, machine_t *m, walker_t *t, enum moment moment, uint64_t pc) {
  uint64_t place = pc << 2 | moment;
  if (t->round == c->version) return;
  if (t->version != c->version) {
    t->most = 1;
  } else if (t->place == place && (t->moved || moment != RESUMED) && t->state == state_of(&m->cpu, t)) {
    t->round = c->version;
    c->round++;
    c->ever = true;
    return;
  } else if (++t->steps < t->most) {
    return;
  } else {
    t->most *= 2;
  }
  t->steps = 0;
  t->version = c->version;
  t->place = place;
  t->moved = false;
  t->state = state_of(&m->cpu, t);
}

// ---- memory ----

static uint64_t physical(circle_t *c, machine_t *m, uint64_t va) {
  if ((va & PAGE_MASK) != c->page || m->cpu.satp != c->space) {
    uint64_t pa;
    if (!cpu_translate_quiet(&m->cpu, m->cpu.satp, va & PAGE_MASK, &pa)) return NEVER;
    c->page = va & PAGE_MASK;
    c->space = m->cpu.satp;
    c->frame = pa;
  }
  return c->frame + (va & (PAGE_SIZE - 1));
}

// Memory that nobody has changed since the beginning means the same to all. A word that one thread
// alone uses is part of its state, even if it changes. Any other change is one for everybody.
static void use(circle_t *c, machine_t *m, uint64_t va, bool changes) {
  uint32_t self = c->thread;
  uint64_t pa = physical(c, m, va), word = (pa >> 3) + 1;
  if ((pa & PAGE_MASK) == m->clock_page) something_changed(c);
  uint32_t *owner = changes ? map_put(&c->owners, word) : map_get(&c->owners, word);
  if (!owner || *owner == self + 1) return;
  bool news = changes || *owner != OF_SEVERAL;
  *owner = *owner ? OF_SEVERAL : self + 1;
  if (news) something_changed(c);
}

static void see_access(observer_t *o, machine_t *m, const access_t *a) {
  circle_t *c = (circle_t *)o;
  if (c->inner && c->inner->access) c->inner->access(c->inner, m, a);
  walker_t *t = walker(c, m);
  if (!t) {
    something_changed(c);
    return;
  }
  bool changes = a->old != a->value;
  use(c, m, a->va, changes);
  if ((a->va & 7) + a->size > 8) use(c, m, a->va + a->size - 1, changes);
  for (uint32_t i = 0; changes && i < a->size; i++) {
    uint8_t old = (uint8_t)(a->old >> 8 * i), new = (uint8_t)(a->value >> 8 * i);
    if (old != new) t->own ^= mix(a->va + i, old) ^ mix(a->va + i, new);
  }
  if (!a->by_kernel) step(c, m, t, IN_ACCESS, a->pc);
}

// ---- the kernel ----

static void see_syscall(observer_t *o, machine_t *m, uint64_t pc) {
  circle_t *c = (circle_t *)o;
  if (c->inner && c->inner->syscall) c->inner->syscall(c->inner, m, pc);
  walker_t *t = walker(c, m);
  if (!t) return;
  t->call = m->cpu.x[17];
  step(c, m, t, IN_CALL, pc);
}

static void see_resumed(observer_t *o, machine_t *m) {
  circle_t *c = (circle_t *)o;
  if (c->inner && c->inner->resumed) c->inner->resumed(c->inner, m);
  c->page = 0;
  walker_t *t = walker(c, m);
  if (c->resumed) c->resumed->moved |= m->cpu.stretches != c->stretches;
  c->resumed = t;
  c->stretches = m->cpu.stretches;
  if (!t) return;
  if (t->call != NO_CALL && !syscall_changes_nothing(t->call, m->cpu.x[10])) something_changed(c);
  t->call = NO_CALL;
  step(c, m, t, RESUMED, m->cpu.pc);
}

static void see_fault(observer_t *o, machine_t *m) {
  circle_t *c = (circle_t *)o;
  if (c->inner && c->inner->fault) c->inner->fault(c->inner, m);
  if (m->cpu.trap_cause != CAUSE_ECALL_U) something_changed(c);
}

static void see_call(observer_t *o, machine_t *m, uint64_t target, uint64_t back) {
  circle_t *c = (circle_t *)o;
  if (c->inner && c->inner->call) c->inner->call(c->inner, m, target, back);
}

static void see_choice(observer_t *o, machine_t *m, const choice_t *choice) {
  circle_t *c = (circle_t *)o;
  if (c->inner && c->inner->choice) c->inner->choice(c->inner, m, choice);
  if (choice->why == WHY_BLOCK) something_changed(c);
}

static void see_event(observer_t *o, machine_t *m, const uint64_t *arg) {
  circle_t *c = (circle_t *)o;
  if (c->inner && c->inner->event) c->inner->event(c->inner, m, arg);
  if (arg[0] == EVENT_YIELD) return;
  if (arg[0] == EVENT_FREE || arg[0] == EVENT_COPY) map_clear(&c->owners);  // other memory has these addresses now
  c->page = c->task = 0;
  something_changed(c);
}

// ---- the look ----

static bool somebody_will_wake_up(const machine_t *m) {
  const schedule_t *s = &m->schedule;
  for (uint32_t i = 0; i < s->thread_count; i++)
    if (s->threads[i].alarm > machine_time(m)) return true;
  return false;
}

enum stop_reason circle_look(machine_t *m, uint64_t limit) {
  if (m->cpu.surprises) return STOP_LIMIT;
  circle_t c = {.observer = {.access = see_access, .fault = see_fault, .syscall = see_syscall, .resumed = see_resumed,
                             .call = see_call, .choice = see_choice, .event = see_event},
                .inner = m->observer, .version = 1, .clock_reads = m->cpu.clock_reads};
  c.walkers = calloc(MAX_THREADS, sizeof *c.walkers);
  if (!c.walkers) abort();
  for (uint32_t i = 0; i < MAX_THREADS; i++) c.walkers[i].call = UNKNOWN_CALL;
  if (!c.inner) cpu_flush_code(&m->cpu);
  m->observer = &c.observer;

  enum stop_reason reason = STOP_LIMIT;
  uint64_t version = 0, quiet = 0;
  const schedule_t *s = &m->schedule;
  for (uint64_t pieces = 1; reason == STOP_LIMIT && m->cpu.icount < limit; pieces++) {
    uint64_t end = m->cpu.icount + PIECE;
    reason = machine_run(m, end < limit ? end : limit);
    if (m->cpu.clock_reads != c.clock_reads) something_changed(&c);
    c.clock_reads = m->cpu.clock_reads;
    bool changed = c.version != version;
    quiet = !changed && c.round == s->runnable ? quiet + 1 : 0;
    version = c.version;
    // In a circle everybody has shown after one turn what memory they use, and after another one that they come back.
    uint64_t turn = (uint64_t)PIECES_PER_TURN * s->runnable;
    if (pieces >= (c.ever ? 2 * turn + FIRST_PIECES : FIRST_PIECES) && (changed || !quiet)) break;
    if (reason == STOP_LIMIT && quiet >= SETTLED && !m->cpu.surprises && !somebody_will_wake_up(m)) reason = STOP_CIRCLE;
  }

  m->observer = c.inner;
  if (!c.inner) cpu_flush_code(&m->cpu);
  free(c.walkers), free(c.owners.entries);
  return reason;
}
