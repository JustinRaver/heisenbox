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

typedef struct {
  uint32_t thread, next;  // names of the thread that ran and of the one that runs instead
  uint32_t why, point, count;
  uint64_t delay;         // machine time that passes at that moment, in nanoseconds
} departure_t;

// An instruction before which a thread may be stopped: a place in a page of code, named by
// the contents of the page, so that it stays the same wherever the page is loaded.
typedef struct {
  uint64_t page;
  uint32_t slot;
  uint64_t hits;          // how often all threads together met it in the profile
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
} choice_t;

typedef struct {
  uint64_t task;          // address of its task_struct in the guest
  uint64_t comm;          // physical address of its name there
  uint32_t name;          // the same in every schedule: made from the parent's name and a number
  uint32_t parent, children;
  int32_t pid, process;
  bool system;            // the agent: always runs first, never part of a schedule
  uint32_t ended;         // 0 while it lives, then its place in the order of endings
  int64_t end_code;       // as the kernel sees it: the exit code times 256, or a signal
  uint64_t end_pc;        // where its user code stood at that time
  uint32_t met[WHY_KINDS];
  uint32_t ticks;         // since it was last chosen
  uint64_t resume_at;     // it was stopped before this instruction and is to pass it now
  int64_t priority;
} thread_t;

enum mode { FOLLOW_DEFAULT, FOLLOW_LIST, FOLLOW_PLAN };

// A schedule given by a rule instead of a list: see explore.c.
#define MAX_ALARMS 8
enum rule {
  RULE_ORDER,             // the default order, except where an alarm goes off
  RULE_PRIORITY,          // the thread with the highest random priority runs; alarms lower it
  RULE_WALK,              // switch at random, at one of `walk` points
};
typedef struct {
  enum rule rule;
  uint64_t seed;
  uint32_t walk;
  uint32_t alarms;
  struct {
    uint32_t point;
    uint64_t hit;         // counted over all threads
    uint64_t delay;
  } alarm[MAX_ALARMS];
} plan_t;

typedef struct {
  thread_t *threads;
  uint32_t thread_count;
  map_t by_task;
  uint32_t last;          // who had the processor last
  bool started;

  const points_t *points;
  uint32_t *hits;         // by thread and point
  uint64_t *totals;       // by point
  bool *armed;            // points at which something may have to happen

  enum mode mode;
  plan_t plan;
  uint64_t random;
  int64_t lowest;
  const departure_t *list;
  uint32_t list_count;
  map_t list_index;

  // What happened since the last choice.
  bool interrupted, yielded, woke;
  uint32_t point;
  uint64_t delay;

  bool record;
  departure_t *log;
  uint32_t log_count, log_cap;
  uint32_t choices, switches, endings;
  uint64_t path;          // hash of all choices so far
} schedule_t;

uint32_t points_add(points_t *p, uint64_t page, uint32_t slot);

void schedule_init(schedule_t *s);
void schedule_start(schedule_t *s);
void schedule_restore(schedule_t *s, const thread_t *threads, uint32_t count, uint32_t last, bool started);
void schedule_use_points(schedule_t *s, const points_t *points);
void schedule_follow_default(schedule_t *s);
void schedule_follow_plan(schedule_t *s, const plan_t *plan);
void schedule_follow_list(schedule_t *s, const departure_t *list, uint32_t count);

thread_t *schedule_find(schedule_t *s, uint64_t task);

// The guest kernel asks which of the tasks listed at pa shall run.
int64_t schedule_choose(machine_t *m, uint64_t pa, uint64_t count);
void schedule_event(machine_t *m, const uint64_t *arg);

// A thread stands before a point. Returns true if it has to give way first.
bool machine_point(cpu_t *c, uint32_t point, uint64_t pc);
uint32_t machine_find_point(cpu_t *c, const code_page_t *page, uint32_t slot);

#endif
