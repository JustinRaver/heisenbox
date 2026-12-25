// Decides which guest thread runs, wherever there is a choice.
//
// The default order is dull on purpose: a thread keeps the processor until it has to wait,
// then the next one in order of creation gets it. A schedule is nothing but the list of its
// departures from that order. Each departure is tied to a thread and to how often that thread
// has been in the same situation, never to a clock, so a list still means something after
// some of its entries have been taken out.
#ifndef HEISENBOX_SCHEDULE_H
#define HEISENBOX_SCHEDULE_H

#include <stdbool.h>
#include <stdint.h>

#include "coverage.h"
#include "cpu.h"
#include "map.h"

typedef struct machine machine_t;

#define NOBODY UINT32_MAX
#define MAX_THREADS 4096

enum why {
  WHY_POINT,  // the thread stood before a scheduling point and was taken off the processor
  WHY_BLOCK,  // it had to wait for something, or has ended
  WHY_WAKE,   // it created a thread or woke one up
  WHY_YIELD,  // it asked to be replaced
  WHY_TICK,   // the clock ticked
  WHY_KINDS
};

// What the guest kernel tells. The first argument is the event, the second one a thread: the new
// one, the one that ends or wakes up, or else the one that runs.
enum event {
  EVENT_FORK,             // its number, that of its process, its parent, where its name is
  EVENT_EXEC,
  EVENT_EXIT,             // the exit code, where it stood
  EVENT_MMAP,             // start, end, offset in the file, where its path is
  EVENT_WAKE,
  EVENT_YIELD,
  EVENT_TIMER,            // nanoseconds
  EVENT_CLOCK,            // physical address of the page in which programs find the time of the last tick
  EVENT_FREE,             // physical address and size of pages that nobody uses any more
  EVENT_COPY,             // physical addresses of a page and of the copy with which the process goes on
};

typedef struct {
  uint32_t thread, next;  // names of the thread that ran and of the one that runs instead
  uint32_t why, point, count;
  uint64_t delay;         // machine time that passes at that moment, in nanoseconds
} departure_t;

// Where it is most promising to stop a thread: before memory that no lock guards is touched for the
// user's own code; before it is touched for any code; or anywhere else.
enum rank { OWN_POINT, OPEN_POINT, OTHER_POINT, RANKS };

// An instruction before which a thread may be stopped: a place in a page of code, named by
// the contents of the page, so that it stays the same wherever the page is loaded.
typedef struct {
  uint64_t page;
  uint32_t slot;
  bool own;               // in source code of the user, or in a function that it calls
  enum rank rank;
} point_t;

typedef struct {
  point_t *list;
  uint32_t count, cap;
  map_t index;
} points_t;

typedef struct {
  enum why why;
  uint32_t from, to;      // indices of threads
  uint32_t dull;          // whom the default order would have taken
  uint32_t next;          // whom it takes if `from` does not go on
} choice_t;

typedef struct {
  uint64_t task;          // address of its task_struct in the guest
  uint64_t comm;          // physical address of its name there
  uint32_t name;          // the same in every schedule: made from the parent's name and a number
  uint32_t parent, children;
  uint32_t age;           // how many mappings the machine had when it was created
  int32_t pid, process;
  bool system;            // the agent: always runs first, never part of a schedule
  bool gone;              // it had ended before the test began
  uint32_t ended;         // 0 while it lives, then its place in the order of endings
  int64_t end_code;       // as the kernel sees it: the exit code times 256, or a signal
  uint64_t end_pc;        // where its user code stood at that time
  uint32_t met[WHY_KINDS];
  uint32_t ticks;         // since it was last chosen
  uint64_t resume_at;     // it was stopped before this instruction and is to pass it now
  bool alarm;             // a call of it has started a timer, see schedule_has_alarm
  uint64_t alarm_at;      // the stretches in user code until then
  int64_t priority;
} thread_t;

// What a run is to follow: a list of departures, and a rule where the list says nothing. An
// empty plan is the default order. See search.c for how plans are made.
#define MAX_ALARMS 8
#define NEVER UINT64_MAX
enum rule {
  RULE_ORDER,             // the default order, except where an alarm goes off
  RULE_PRIORITY,          // the thread with the highest random priority runs; alarms lower it
  RULE_WALK,              // switch at random, at one of `walk` points of `walk_rank` or a better one
};
typedef struct {
  const departure_t *list;
  uint32_t count;
  uint64_t handover;      // after so many choices the list ends and the rule begins, or 0: both apply
  enum rule rule;
  uint64_t seed;
  uint32_t walk;
  enum rank walk_rank;
  uint64_t pause;         // with RULE_WALK: how much time passes at each switch
  uint32_t alarms;
  struct {
    uint32_t point;       // or NO_POINT: at the choice with the number `hit`, another thread is taken
    uint64_t hit;         // counted over all threads, among the contested ones unless there is a delay
    uint64_t delay;
    uint32_t until;       // the thread waits until another one passes this point and touches the same memory; or NO_POINT
    uint32_t next;        // who runs then: a thread by its name or its kind, or 0
  } alarm[MAX_ALARMS];
} plan_t;

// The timers and timeouts that the program has started: the longest of each power of two, in
// nanoseconds.
#define TIMERS 64

// A thread at a point.
typedef struct {
  uint32_t hits;          // how often it has been there
  uint32_t stop;          // the next hit at which the list wants it to give way, or 0
} tally_t;

// What a snapshot has to keep.
typedef struct {
  thread_t *threads;
  uint32_t thread_count, last;
  bool started, yielded, woke;
  uint64_t begun_at, timers[TIMERS];
} schedule_saved_t;

typedef struct {
  thread_t *threads;
  uint32_t thread_count;
  map_t by_task;
  uint32_t last;          // who had the processor last
  uint32_t runnable;      // how many could run then, itself included
  uint64_t last_choice;   // and when that was, on the machine's clock
  uint64_t chosen_at;     // and the stretches in user code until then, or NEVER while somebody else runs
  uint64_t timers[TIMERS];
  bool started;
  uint32_t older;         // threads that existed when the test began. The next one is its first.
  uint64_t begun_at;      // the instruction count at the first choice. From then on points count.

  const points_t *points;
  uint32_t point_count;   // when the tables below were made
  tally_t *tallies;       // by thread and point
  uint64_t *totals;       // by point
  uint64_t *contested;    // by point: only while another thread could run
  bool *armed;            // points that an alarm is about

  map_t kinds;            // name of a thread to its kind, as far as the profile knows it
  coverage_t *coverage;   // null if nobody wants to know

  plan_t plan;
  uint64_t random;
  int64_t lowest, highest;
  uint32_t held, until;   // who waits for another thread to pass which point
  uint32_t held_at;       // the memory that it is about to touch
  uint32_t favoured;      // the thread that is to run now, by name or kind, or 0
  bool passed;            // it has happened just now
  uint64_t rule_end;      // the instruction count at which the rule ends
  bool rule_over;
  map_t list_index;       // of the departures, and of the first one of a thread at a point
  uint32_t *list_later;   // for each departure the next one of the same thread at the same point, plus one, or 0
  uint32_t list_cap;

  // What happened since the last choice.
  bool interrupted, yielded, woke;
  uint32_t point;
  uint64_t delay;

  bool record;
  departure_t *log;
  uint32_t log_count, log_cap;
  uint32_t switches, endings;
  uint64_t choices;
  uint64_t departed_at;   // the instruction count at the last departure
  uint64_t path;          // hash of all choices so far
} schedule_t;

uint32_t points_add(points_t *p, uint64_t page, uint32_t slot);
const point_t *points_find(const points_t *p, uint64_t page, uint32_t slot);  // null if it is none

void schedule_init(schedule_t *s);
void schedule_start(schedule_t *s);
void schedule_save(const schedule_t *s, schedule_saved_t *saved);
void schedule_restore(schedule_t *s, const schedule_saved_t *saved);
void schedule_use_points(schedule_t *s, const points_t *points);
void schedule_follow(schedule_t *s, const plan_t *plan);

thread_t *schedule_find(schedule_t *s, uint64_t task);

// The guest kernel asks which of the tasks listed at pa shall run.
int64_t schedule_choose(machine_t *m, uint64_t pa, uint64_t count);

// Whether the thread, by its index, will be woken up by a timer. The timers of a system call are
// gone when its thread executes code of its own again, not when they ring: the kernel wakes up a
// thread later than it was asked to, and the thread may sleep again with the same timer.
bool schedule_has_alarm(const machine_t *m, uint32_t thread);
void schedule_event(machine_t *m, const uint64_t *arg);

// A thread stands before a point. Returns true if it has to give way first.
bool machine_point(cpu_t *c, const behind_t *b, const op_t *op, uint64_t pc);

// User code is about to be executed for the first time. Returns its point, or NO_POINT.
uint32_t machine_user_code(cpu_t *c, uint32_t slot);

#endif
