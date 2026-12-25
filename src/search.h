// Looks for a schedule that makes the program under test fail.
//
// Schedule 0 is the default order. After it come schedules with a single forced switch, random
// ones, and variations of kept ones: a schedule is kept if threads met in it as they never did
// before, or if it led to new code. They are tried in generations. Each generation depends
// only on those before it, so the result does not depend on the number of workers.
#ifndef HEISENBOX_SEARCH_H
#define HEISENBOX_SEARCH_H

#include "box.h"
#include "coverage.h"

#define MOST_KINDS 8

// How often a run met each point: in all, and while another thread could have run.
typedef struct {
  uint16_t *total, *contested;
  uint32_t points;
} hits_t;

typedef struct {
  departures_t list;
  hits_t hits;
  uint64_t choices, instructions;
  uint32_t picks;         // how many variations have been tried
  bool new_code, profiled;
} kept_t;

typedef struct {
  box_t *b;
  uint64_t seed;
  uint64_t done;          // schedules tried so far, which is also the number of the next one
  uint64_t instructions, profile_cost;

  bool *open;             // by point: the profile found it open
  struct pair {           // a thread waits at `point` until another has passed `until`
    uint32_t point, until, next, tries;
    bool open;
  } *pairs;
  uint32_t pair_count, pair_cap;
  map_t pair_index;
  uint32_t *unseen;       // open pairs that have not met like this in any run
  uint32_t unseen_count, unseen_cap;

  uint64_t choices;       // in the default order
  hits_t in_order;        // the same
  uint32_t kind[MOST_KINDS], kinds;  // of threads
  uint32_t *tried;        // by point: how many of the single switches there have been tried
  uint64_t singles, singles_tried;
  uint32_t level, cursor;
  bool open_done;         // the single switches at open points have all been tried

  hits_t most;            // the highest numbers of all kept runs
  kept_t *kept;
  uint32_t kept_count, kept_cap;
  uint32_t profiled;      // all kept ones below this number have been profiled

  coverage_t coverage;
  uint8_t *seen;          // by pair of instructions: the counts seen so far, as bits
  map_t code, paths;
  uint64_t different;     // schedules that were really different
} search_t;

typedef struct {
  uint64_t number;
  outcome_t outcome;
  departures_t departures;
} failure_t;

void search_init(search_t *s, box_t *b, uint64_t seed);

// Tries the next generation, at most so many schedules. Returns true if one of them fails;
// of several it reports the one with the lowest number.
bool search_step(search_t *s, uint64_t most, failure_t *failure);

// Shortens a failing schedule until every departure in it is needed.
void shrink(const search_t *s, failure_t *failure);

// The n-th hit of a point in the default order as a schedule with one forced switch, to a
// thread of a certain kind.
typedef struct {
  uint32_t point, hit, next;
} single_t;
plan_t single_plan(single_t single);

// Lists them, those at open points first: the first hit of each point for every kind, then
// the second of each, and so on, so that no loop can crowd out the rest.
uint64_t list_singles(const search_t *s, single_t *list, uint64_t most);

#endif
