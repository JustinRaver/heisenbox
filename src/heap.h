// Follows the calls to malloc and its relatives, so that a piece of heap memory can be
// described by who allocated it, and who has freed it since.
#ifndef HEISENBOX_HEAP_H
#define HEISENBOX_HEAP_H

#include "machine.h"
#include "map.h"

#define NEAR_FRAMES 8

// Where a thread was: the instruction and the innermost calls around it.
typedef struct {
  uint64_t pc, back[NEAR_FRAMES];
  uint8_t depth;
} spot_t;

typedef struct {
  uint64_t start, size;
  uint64_t made, freed;    // when, in the order of the caller; freed is NEVER while it lasts
  int32_t process;
  uint32_t maker, freer;   // threads
  spot_t made_at, freed_at;
} block_t;

typedef struct {
  block_t *blocks;
  uint32_t count, cap;
  map_t by_start;          // number of the last block that began there, plus one
} heap_t;

enum allocator {
  NO_ALLOCATOR, ALLOCATES, ALLOCATES_ARRAY, ALLOCATES_ALIGNED, ALLOCATES_TO, REALLOCATES, REALLOCATES_ARRAY, FREES
};

// A call to one of these functions that is under way.
typedef struct {
  enum allocator kind;     // NO_ALLOCATOR if there is none
  uint64_t arg[3];
  spot_t at;
} allocation_t;

// Recognizes the function by its name, null if that is unknown.
enum allocator allocator_named(const char *function);

void heap_call(heap_t *h, const allocation_t *a, int32_t process, uint32_t thread, uint64_t now);
void heap_return(heap_t *h, machine_t *m, const allocation_t *a, uint64_t result, int32_t process, uint32_t thread, uint64_t now);

// The block that contained the address at that moment, or the last one that did if it had been
// freed by then. Null if there was none.
const block_t *heap_find(const heap_t *h, int32_t process, uint64_t address, uint64_t when);
void heap_free(heap_t *h);

#endif
