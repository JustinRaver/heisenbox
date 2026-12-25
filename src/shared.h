// Finds the guest memory that several threads touch and at least one of them changes, by
// marking every 8 bytes with who has touched them. Used by the profile and the explanation.
#ifndef HEISENBOX_SHARED_H
#define HEISENBOX_SHARED_H

#include "machine.h"

typedef struct {
  uint32_t *marks;         // for every 8 bytes of guest memory
  size_t size;
  uint64_t page, base;     // the last translation
  uint64_t task;           // the thread that runs, and its index
  uint32_t thread;
} shared_t;

void shared_init(shared_t *s, const machine_t *m);
void shared_free(shared_t *s);

// To be called whenever the kernel has run: addresses may mean something else now.
void shared_forget(shared_t *s);

// The index of the running thread, or NOBODY if it is not part of the test.
uint32_t shared_thread(shared_t *s, machine_t *m);

// Where the marks of this address are kept, which also serves as its number. NOBODY if the
// address is not mapped.
uint32_t shared_granule(shared_t *s, machine_t *m, uint64_t va);

void shared_mark(shared_t *s, uint32_t granule, uint32_t thread, bool writes);
bool shared_conflicts(const shared_t *s, uint32_t granule);

#endif
