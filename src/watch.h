// Runs a schedule under observation and writes down what might matter for the explanation:
// every use of shared memory, every system call, every change of threads, and the heap. Everything gets a number,
// its order, and that is what "when" means here.
#ifndef HEISENBOX_WATCH_H
#define HEISENBOX_WATCH_H

#include "box.h"
#include "heap.h"
#include "names.h"
#include "python.h"
#include "shared.h"

typedef struct {
  uint64_t back, sp;
} call_t;

#define OUTER_CALLS 256
#define OUTER_DEPTH 24

typedef struct {
  call_t *calls;
  uint32_t count, cap;
  uint64_t pc;             // where it was seen last, 0 before its first step
  uint32_t age;            // the age of that moment, see names.h
  uint64_t space;          // the page table of its program then
  bool in_system;
  bool moves_data;         // the kernel may use memory of the program for this call
  uint16_t system;         // the number of the call
  uint64_t born, ended;    // when
  bool has_ended;
  char comm[17];
  struct {
    uint64_t target, order;
    uint32_t depth, age;
  } outer[OUTER_CALLS];    // the functions it called close to the start of its stack, and when first
  uint32_t outer_count;
  uint64_t outer_seen[64];
  uint64_t calling;        // number of its system call in the list, plus one, while it lasts
  uint64_t resumed;        // when it last came back from the kernel
  uint32_t allocating;     // how many calls deep malloc or a relative was called, 0 if it is not running
  uint64_t allocating_since;  // the number of entries at that time
  allocation_t allocation;
  uint64_t stack_low, stack_high;
  struct {
    uint64_t pc, va, sp, order;
    uint32_t block;        // that had the address
    enum access_kind kind;
    bool is_jump;          // there is no code
    bool mapped;           // there is memory, but not for this
  } fault;                 // the last time it could not go on; mostly the kernel repairs that
} tracked_t;

typedef struct {
  uint64_t order;          // position among everything that was written down
  uint32_t thread, granule;
  uint32_t nth;            // how often the thread has done this at this place by now
  uint32_t block;          // the heap block with the address, or NO_BLOCK
  uint32_t target, old_target;  // the blocks to which `value` and `old` point, or NO_BLOCK
  uint32_t age;
  access_t access;         // `pc` is the system call if the kernel does it
  uint64_t back[NEAR_FRAMES];  // the innermost calls at that time
  uint8_t depth;
  bool by_allocator;       // malloc or a relative did this for its own purposes
  uint16_t system;         // the number of the system call if the kernel does it
} entry_t;

typedef struct {
  uint64_t order;
  choice_t choice;
  uint64_t pc;             // where the thread that lost the processor stood
  uint64_t delay;
  uint64_t back[MAX_FRAMES];
  uint32_t age;
  uint8_t depth;
  bool passes_over;        // choice.next was not chosen either, though it had not even begun
} change_t;

typedef struct {
  uint64_t order, pc, number, arg[6], result;
  uint32_t thread, age;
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
  files_t *files;          // the programs so far. Those of the run are added.
  map_t functions;         // what allocator_at() knows already, plus one
  heap_t heap;
  tracked_t *threads;
  uint64_t order;
  entry_t *entries;        // a ring: only the last ones are kept
  uint64_t entry_count;
  change_t *changes;
  uint32_t change_count, change_cap;
  map_t executed;          // how often, by thread, instruction and place
  system_t *systems;       // a ring, too
  uint64_t system_count;
  python_trace_t python;
  moments_t *moments;      // null if nobody wants to look
  bool hangs;              // known before the run: what it does for ever must not push out how it came to that
  uint64_t last_departure; // the same: the instruction at which it departs from the default order for the last time
  bool full;               // nothing more is written down
  uint64_t departed_at, entries_then, systems_then;  // the last departure so far
};

#define MOST_ENTRIES (1u << 17)
#define MOST_SYSTEMS (1u << 14)

outcome_t watch(box_t *b, const departures_t *d, watch_t *w);

// Runs the schedule of an earlier watch once more, writing down the same, and stops by at these moments.
void watch_again(box_t *b, const departures_t *d, watch_t *w, moments_t *moments);
void watch_free(watch_t *w);

// The innermost calls of a thread at the end of the run. Returns how many it has written.
uint8_t watch_calls(const tracked_t *t, uint64_t *back, uint32_t most);

// The same in another run if this is the same place there: heap blocks can have other addresses.
uint64_t watch_place(const watch_t *w, uint32_t block, uint64_t va);

// The bytes of the granule that an access touches, as bits.
static inline uint32_t bytes_of(const access_t *a) { return ((1u << a->size) - 1) << (a->va & 7) & 0xff; }

// Those that a write has changed.
static inline uint32_t changed_bytes(const access_t *a) {
  uint32_t changed = 0;
  for (uint32_t i = 0; i < a->size; i++) changed |= (uint32_t)((a->value ^ a->old) >> 8 * i & 0xff ? 1 : 0) << i;
  return changed << (a->va & 7) & 0xff;
}

static inline const entry_t *entry_at(const watch_t *w, uint64_t i) { return &w->entries[i % MOST_ENTRIES]; }
static inline uint64_t first_entry(const watch_t *w) { return w->entry_count > MOST_ENTRIES ? w->entry_count - MOST_ENTRIES : 0; }
static inline const system_t *system_at(const watch_t *w, uint64_t i) { return &w->systems[i % MOST_SYSTEMS]; }
static inline uint64_t first_system(const watch_t *w) { return w->system_count > MOST_SYSTEMS ? w->system_count - MOST_SYSTEMS : 0; }

#endif
