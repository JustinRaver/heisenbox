// Runs a schedule under observation and writes down what might matter for the explanation:
// every use of shared memory, every system call, every change of threads, and the heap.
#ifndef HEISENBOX_WATCH_H
#define HEISENBOX_WATCH_H

#include "box.h"
#include "heap.h"
#include "names.h"
#include "shared.h"

typedef struct {
  uint64_t back, sp;
} call_t;

#define OUTER_CALLS 256
#define OUTER_DEPTH 24

typedef struct {
  call_t *calls;
  uint32_t count, cap;
  uint64_t pc;             // where it was seen last
  uint64_t space;          // the page table of its program then
  bool in_system;
  char comm[17];
  struct {
    uint64_t target;
    uint32_t depth;
  } outer[OUTER_CALLS];    // the functions it called close to the start of its stack
  uint32_t outer_count;
  uint64_t outer_seen[64];
  uint64_t calling;        // number of its system call in the list, plus one, while it lasts
  uint64_t resumed;        // when it last came back from the kernel
  uint32_t allocating;     // how many calls deep malloc or a relative was called, 0 if it is not running
  allocation_t allocation;
  uint64_t stack_low, stack_high;
} tracked_t;

typedef struct {
  uint64_t order;          // position among everything that was written down
  uint32_t thread, granule;
  uint32_t nth;            // how often the thread has executed this instruction by now
  access_t access;
  uint64_t back[NEAR_FRAMES];  // the innermost calls at that time
  uint8_t depth;
  bool by_allocator;       // malloc or a relative did this for its own purposes
} entry_t;

typedef struct {
  uint64_t order;
  choice_t choice;
  uint64_t pc;             // where the thread that lost the processor stood
  uint64_t delay;
  uint64_t back[MAX_FRAMES];
  uint8_t depth;
} change_t;

typedef struct {
  uint64_t order, pc, number, arg[6], result;
  uint32_t thread;
  bool returned, waited;   // it waited if other threads had to run before it could return
  uint64_t returned_at;    // position of the return, only if it waited
  char path[80];
  uint64_t back[NEAR_FRAMES];
  uint8_t depth;
} system_t;

typedef struct watch watch_t;

// Positions among everything that is written down at which the caller wants to see the machine.
typedef struct moments moments_t;
struct moments {
  const uint64_t *orders;  // in rising order, repeats allowed
  uint32_t count, next;
  void (*reached)(moments_t *at, const watch_t *w, machine_t *m, uint32_t index);
};

struct watch {
  observer_t observer;
  shared_t shared;
  bool second;
  const map_t *also;       // instructions to write down even if their memory is not shared
  const files_t *files;    // with the symbols of malloc and its relatives, null if the heap does not matter
  map_t functions;         // what kind of allocator the function at an address is, plus one
  heap_t heap;
  tracked_t *threads;
  uint64_t order;
  entry_t *entries;        // a ring: only the last ones are kept
  uint64_t entry_count;
  change_t *changes;
  uint32_t change_count, change_cap;
  map_t executed;          // how often, by thread and instruction
  system_t *systems;       // a ring, too
  uint64_t system_count;
  moments_t *moments;      // null if nobody wants to look
};

#define MOST_ENTRIES (1u << 17)
#define MOST_SYSTEMS (1u << 14)

outcome_t watch(box_t *b, const departures_t *d, watch_t *w);

// Runs the schedule of an earlier watch once more, writing down the same, and stops by at these moments.
void watch_again(box_t *b, const departures_t *d, watch_t *w, moments_t *moments);
void watch_free(watch_t *w);

// The innermost calls of a thread at the end of the run. Returns how many it has written.
uint8_t watch_calls(const tracked_t *t, uint64_t *back, uint32_t most);

static inline const entry_t *entry_at(const watch_t *w, uint64_t i) { return &w->entries[i % MOST_ENTRIES]; }
static inline uint64_t first_entry(const watch_t *w) { return w->entry_count > MOST_ENTRIES ? w->entry_count - MOST_ENTRIES : 0; }
static inline const system_t *system_at(const watch_t *w, uint64_t i) { return &w->systems[i % MOST_SYSTEMS]; }
static inline uint64_t first_system(const watch_t *w) { return w->system_count > MOST_SYSTEMS ? w->system_count - MOST_SYSTEMS : 0; }

#endif
