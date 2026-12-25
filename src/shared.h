// Finds the memory that several threads touch and at least one of them changes, by marking every
// 8 bytes with who has touched them. That takes two passes over the same run: the first one sets
// the marks, the second one can ask for them. Used by the profile and the explanation.
//
// Processes can share memory under different addresses, so it is told apart by physical pages. But
// a page has one life after another: when the kernel has taken it back and gives it to somebody
// else, it means something else.
#ifndef HEISENBOX_SHARED_H
#define HEISENBOX_SHARED_H

#include "machine.h"

#define PAGE_GRANULES 512

typedef struct {
  bool second;             // the pass
  uint32_t *life_of;       // by physical page: the number of its present life, 0 while nobody has touched it
  uint32_t pages;
  struct life {
    uint32_t marks;        // which piece of the marks it has, or NOBODY if they do not matter
    uint64_t space;        // the page table of the only process that has used it, or 0
  } *lives;
  uint32_t life_count, life_cap, known;  // begun in this pass, and in the first one
  uint32_t (*marks)[PAGE_GRANULES];
  uint32_t marks_count, marks_cap;
  uint32_t *unused, unused_count, unused_cap;  // pieces of marks for new lives
  uint64_t page, space;    // the last translation
  uint32_t first;          // number of the first granule of that page
  uint64_t task;           // the thread that was asked for last, and its index
  uint32_t thread;
} shared_t;

void shared_init(shared_t *s, const machine_t *m);
void shared_free(shared_t *s);
void shared_begin(shared_t *s, bool second);

// To be called whenever the kernel has run: addresses may mean something else now.
static inline void shared_forget(shared_t *s) { s->page = 0; }

// To be called for every event of the guest kernel.
void shared_event(shared_t *s, const machine_t *m, const uint64_t *arg);

// The index of the thread that runs, or on whose behalf the kernel does. NOBODY if it is not
// part of the test.
uint32_t shared_thread(shared_t *s, machine_t *m);

// The number of the 8 bytes around this address: the same in both passes, and never used for other
// memory. NOBODY if the address is not mapped.
uint32_t shared_granule(shared_t *s, machine_t *m, uint64_t va);

// For the first pass.
void shared_mark(shared_t *s, uint32_t granule, uint32_t thread, bool writes);

// Whether threads other than this one have touched it so far, as far as they still live.
bool shared_with_others(const shared_t *s, const machine_t *m, uint32_t granule, uint32_t thread);

// For the second pass.
bool shared_conflicts(const shared_t *s, uint32_t granule);

// Calls `visit` for every 8 bytes between two addresses that anybody has touched.
void shared_range(shared_t *s, machine_t *m, uint64_t from, uint64_t to, void (*visit)(void *context, uint32_t granule), void *context);

#endif
