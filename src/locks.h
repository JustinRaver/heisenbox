// Recognizes locks without knowing the library they come from. If a thread changes a word with
// an atomic instruction and later changes it back, then the word is a lock that the thread
// holds in between: nobody else can have taken it from its free value meanwhile.
#ifndef HEISENBOX_LOCKS_H
#define HEISENBOX_LOCKS_H

#include "machine.h"
#include "map.h"

#define MOST_HELD 8

typedef struct {
  struct lock_word {
    uint64_t place, free_value;
    uint32_t holder;       // NOBODY while it is free
    bool no_lock;          // somebody else has set it free: rather a signal or a counter
  } *words;
  uint32_t word_count, word_cap;
  map_t word_index;

  struct holder {
    uint32_t count, set;
    uint32_t held[MOST_HELD];  // indices of words
  } holder[MAX_THREADS];

  struct lock_set {
    uint32_t count, word[MOST_HELD];
  } *sets;                 // every combination that a thread held; the first one is empty
  uint32_t set_count, set_cap;
  map_t set_index;
} locks_t;

void locks_init(locks_t *l);
void locks_free(locks_t *l);

// Another run begins. What was no lock in the last one is none in this one.
void locks_begin(locks_t *l);

// The number of the set of locks that the thread holds.
static inline uint32_t locks_of(const locks_t *l, uint32_t thread) { return l->holder[thread].set; }
bool locks_overlap(const locks_t *l, uint32_t a, uint32_t b);

// The thread has changed the word at this place of the guest's memory.
void locks_change(locks_t *l, uint32_t thread, uint64_t place, const access_t *a);

#endif
