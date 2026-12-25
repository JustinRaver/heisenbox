// The program under test in a machine, ready to be run again and again from one snapshot.
#ifndef HEISENBOX_BOX_H
#define HEISENBOX_BOX_H

#include "machine.h"

#define MOST_WORKERS 256

typedef struct {
  enum stop_reason reason;
  int64_t exit_code;      // as wait() reports it
  uint64_t instructions;
  uint64_t time;          // on the machine's clock
  uint64_t path;          // hash of who ran in what order
  uint64_t choices;       // how often there was more than one thread to choose from
  uint64_t quiet;         // for how long no thread had run at the end, on the machine's clock
} outcome_t;

typedef struct {
  machine_t *m;
  snapshot_t *start;      // where every run begins
  uint64_t start_count, start_time;  // the moment before the test runs
  uint64_t skipped;       // instructions from there to `start`
  points_t points;
  // A run that goes beyond one of these hangs.
  uint64_t instruction_limit;
  uint64_t time_limit;    // on the machine's clock, in nanoseconds
  uint64_t rule_limit;    // after so many instructions the rule of a plan ends
  uint64_t usual;         // instructions of the default order
  uint64_t patience;      // instructions that another run may need beyond those
  bool impatient;         // because the user wants it so
  int workers;
} box_t;

typedef struct {
  departure_t *list;
  uint32_t count;
} departures_t;

// Takes over a machine that has stopped with STOP_START.
void box_init(box_t *b, machine_t *m, int workers);

// Runs the test in the default order. Returns the instruction count at which there was something to
// choose for the first time, or 0.
uint64_t box_first_choice(box_t *b);

// All runs are the same until that moment. From now on they begin right before it.
void box_skip_to(box_t *b, uint64_t choice);

// Runs the test once from the start.
outcome_t box_run(box_t *b, const plan_t *plan);

// Sets the limits, now that it is known what the default order needs. A rule may slow a program
// down as much as it likes, but then it ends, and the plain default order gets as much work and
// time once more, and a lot of patience: a failure can cost far more than a success. Python takes
// seven times as long if it has to print a traceback. What does not finish then hangs. Mostly a
// proof ends such a run much earlier, see circle.h.
void box_set_limits(box_t *b, uint64_t instructions, uint64_t time);

// The program hangs, that is certain now. Less work is enough to see it again.
void box_expect_hang(box_t *b);

// The same if the only runs of interest end like one that took so many instructions.
void box_expect_end(box_t *b, uint64_t instructions);
bool outcome_fails(const outcome_t *o);
bool outcome_same(const outcome_t *a, const outcome_t *b);

// Runs a plan and returns the departures from the default order that it led to.
departures_t box_record(box_t *b, const plan_t *plan, outcome_t *outcome);

// Runs the jobs 0 to count-1 in worker processes, which see the state of this moment and
// leave nothing behind but what they write to shared memory. Returns the lowest number whose
// job returned true, or count. Jobs above that number may not have run.
typedef bool job_t(box_t *b, void *context, uint64_t job);
uint64_t box_run_jobs(box_t *b, uint64_t count, job_t *job, void *context);
void *shared_memory(size_t size);

#endif
