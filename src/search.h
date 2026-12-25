// Looks for a schedule that makes the program under test fail.
//
// Schedule 0 is the default order. After it come three kinds in turn: the default order with a
// single forced switch; random ones; and variations of kept ones, where a schedule is kept if
// threads met in it as they never did before, or if it led to new code. Most switches are placed
// in the user's own code. They are tried in generations. Each generation depends only on those
// before it, so the result does not depend on the number of workers.
#ifndef HEISENBOX_SEARCH_H
#define HEISENBOX_SEARCH_H

#include "box.h"
#include "coverage.h"
#include "names.h"

#define MOST_KINDS 8
#define MOST_PAUSES 6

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

// Only the first one learns from its runs. The others are there to compare it with.
enum strategy {
  SEARCH_GUIDED,
  SEARCH_PCT,             // random priorities, lowered at two random points
  SEARCH_RANDOM,          // switches at random points
};

typedef struct {
  box_t *b;
  enum strategy strategy;
  uint64_t seed;
  uint64_t done;          // schedules tried so far, which is also the number of the next one
  uint64_t instructions, profile_cost;

  files_t files;          // the programs of the test, which tell what is the user's own code
  struct pair {           // a thread waits at `point` until another has passed `until`
    uint32_t point, until, next, tries;
    bool open;
  } *pairs;
  uint32_t pair_count, pair_cap;
  map_t pair_index;
  uint32_t *unseen;       // open pairs that have not met like this in any run, those of own points first
  uint32_t unseen_count, unseen_own, unseen_cap;

  uint64_t choices;       // in the default order
  hits_t in_order;        // the same
  uint32_t kind[MOST_KINDS], kinds;  // of threads
  uint64_t timers[TIMERS], longest_pause;
  uint64_t pause[MOST_PAUSES];  // each lets some timer of the program expire, the longest first
  uint32_t pauses;
  map_t tried;            // the single switches that have been tried
  uint64_t singles;       // how many there are
  struct {
    uint32_t level, cursor, highest;
  } single[RANKS];        // the next one at points of this rank, and how often one of them is met at most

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

// A thread is never stopped for longer than `longest_pause` nanoseconds.
void search_init(search_t *s, box_t *b, enum strategy strategy, uint64_t longest_pause, uint64_t seed);

// Tries the next generation, at most so many schedules. Returns true if one of them fails;
// of several it reports the one with the lowest number.
bool search_step(search_t *s, uint64_t most, failure_t *failure);

// A random schedule in which threads take turns only where they have to, and at a few forced switches.
plan_t few_switches(const search_t *s, uint64_t number);

// Shortens a failing schedule until every departure in it is needed.
void shrink(const search_t *s, failure_t *failure);

// The default order with one forced switch at the n-th hit of a point: either to a thread of a
// certain kind, or a pause that lets the timers of the others expire.
typedef struct {
  uint32_t point, hit, next;
  uint64_t pause;
} single_t;
plan_t single_plan(single_t single);

// Lists them, those at open points first: the first hit of each point in every variant, then
// the second of each, and so on, so that no loop can crowd out the rest.
uint64_t list_singles(const search_t *s, single_t *list, uint64_t most);

#endif
