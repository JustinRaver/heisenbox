// Finds the instructions with which threads touch memory that they share. Those are the points
// where a switch between threads can make a difference. What the kernel does to memory for a system call
// counts for the instruction that makes the call, and a call that takes memory away for a write to all of it.
#ifndef HEISENBOX_PROFILE_H
#define HEISENBOX_PROFILE_H

#include "names.h"

#define MOST_FOUND_POINTS 16384
#define MOST_FOUND_PAIRS 65536

// What one worker has found. Two instructions are a pair if different threads touched the
// same memory with them, one after the other, and at least one of them changed it. The pair is
// open if the threads did not hold a common lock then, and could have come in the other order.
typedef struct {
  uint32_t point_count, pair_count, thread_count;
  struct {
    uint32_t name, kind;  // threads that run the same start function are of one kind
  } threads[MAX_THREADS];
  struct {
    uint64_t page;
    uint32_t slot, hits;
    bool own;
    enum rank rank;
  } points[MOST_FOUND_POINTS];
  struct {
    uint32_t first, second;  // indices of points
    uint32_t first_by, second_by;  // names of the threads
    bool open;
  } pairs[MOST_FOUND_PAIRS];
} profile_t;

// Runs the plan twice under observation: the first run finds the shared memory, the second
// one the instructions that touch it. The files tell which of them are the user's own.
void profile_run(box_t *b, const plan_t *plan, files_t *files, profile_t *result);

#endif
