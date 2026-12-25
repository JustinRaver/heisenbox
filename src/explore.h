// Runs the program under test again and again from one snapshot, each time with another
// schedule, until it fails, and then makes the failing schedule as short as possible.
#ifndef HEISENBOX_EXPLORE_H
#define HEISENBOX_EXPLORE_H

#include "machine.h"

typedef struct {
  enum stop_reason reason;
  int64_t exit_code;      // as wait() reports it
  uint64_t instructions;
  uint64_t path;          // hash of who ran in what order
} outcome_t;

typedef struct {
  machine_t *m;
  snapshot_t *start;      // the moment before the test runs
  points_t points;
  uint64_t instruction_limit;
  uint64_t time_limit;    // on the machine's clock, in nanoseconds
  int workers;

  struct single {         // every single forced switch that the default order allows
    uint32_t point;
    uint64_t hit;
  } *singles;
  uint64_t single_count;

  uint64_t runs, instructions, paths;  // counted over all searches
  map_t seen;
} box_t;

typedef struct {
  departure_t *list;
  uint32_t count;
} departures_t;

// Takes over a machine that has stopped with STOP_START.
void box_init(box_t *b, machine_t *m, int workers);

// Goes back to the start and runs the test once, with whatever the schedule is told to follow.
outcome_t box_run(box_t *b);
bool outcome_fails(const outcome_t *o);
bool outcome_same(const outcome_t *a, const outcome_t *b);

// Finds the instructions that touch memory shared between threads. Each round runs the
// program under another schedule.
void explore_profile(box_t *b, uint32_t rounds, uint64_t seed);

// Tries the schedules first, first + 1, ... Number 0 is the default order, then come all
// schedules with one forced switch, then random ones without end. Returns the number of the
// first one that fails, whatever the number of workers, or first + count if none does.
uint64_t explore_search(box_t *b, uint64_t seed, uint64_t first, uint64_t count, outcome_t *outcome);

// Turns a failing schedule into its list of departures and shortens the list until
// every entry is needed. Returns false if the failure cannot be repeated.
bool explore_shrink(box_t *b, uint64_t seed, uint64_t number, const outcome_t *target, departures_t *result);

#endif
