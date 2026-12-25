// Follows the calls to malloc and its relatives, so that a piece of heap memory can be
// described by who allocated it, and who has freed it since.
#ifndef HEISENBOX_HEAP_H
#define HEISENBOX_HEAP_H

#include "machine.h"
#include "map.h"

#define NEAR_FRAMES 8
#define PAGE_OWNERS 512

// Where a thread was: the instruction, the innermost calls around it, and the age of that moment (see names.h).
typedef struct {
  uint64_t pc, back[NEAR_FRAMES];
  uint32_t age;
  uint8_t depth;
} spot_t;

typedef struct {
  uint64_t start, size;
  uint64_t freed;          // when, in the order of the caller; NEVER while it lasts
  uint64_t identity;       // the same in another run for what the same thread allocates in the same way
  uint32_t maker, freer;   // threads
  spot_t made_at, freed_at;
} block_t;

#define NO_BLOCK UINT32_MAX

// Of every 8 bytes the heap knows the block that had them last.
typedef struct {
  block_t *blocks;
  uint32_t count, cap;
  struct owned_page {
    int32_t process;
    uint64_t number;
    uint32_t block;        // that has all of the page, unless there is a list
    uint32_t *list;        // of PAGE_OWNERS blocks, or null
  } *pages;
  uint32_t page_count, page_cap;
  map_t by_page, made;     // the pages, and how often a thread has allocated in the same way
} heap_t;

enum allocator {
  NO_ALLOCATOR, ALLOCATES, ALLOCATES_ARRAY, ALLOCATES_ALIGNED, ALLOCATES_TO, REALLOCATES, REALLOCATES_ARRAY, FREES
};

// A call to one of these functions that is under way.
typedef struct {
  enum allocator kind;     // NO_ALLOCATOR if there is none
  uint64_t arg[3];
  uint32_t block;          // that realloc is to replace, or NO_BLOCK
  spot_t at;
} allocation_t;

// Recognizes the function by its name, null if that is unknown.
enum allocator allocator_named(const char *function);

// Whether a function of a library with this name belongs to the inside of a malloc.
bool allocator_part(const char *function);

void heap_init(heap_t *h);
void heap_free(heap_t *h);
void heap_call(heap_t *h, allocation_t *a, int32_t process, uint32_t thread, uint64_t now);

// `name` is the name of the thread that is the same in every run. Returns the new block, or NO_BLOCK.
uint32_t heap_return(heap_t *h, machine_t *m, const allocation_t *a, uint64_t result, int32_t process, uint32_t thread, uint32_t name, uint64_t now);

// The memory gets another use: what was there is no block any more.
void heap_forget(heap_t *h, int32_t process, uint64_t start, uint64_t size);
void heap_forget_all(heap_t *h, int32_t process);

// The block that has the address, or that had it last. NO_BLOCK if there is none.
uint32_t heap_at(const heap_t *h, int32_t process, uint64_t address);

#endif
