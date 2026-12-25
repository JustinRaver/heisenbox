// Recognizes locks without knowing the library they come from. If a thread changes a word with
// an atomic instruction and later changes it back, then the word is a lock that the thread
// holds in between: nobody else can have taken it from its free value meanwhile.
//
// Some locks are plain variables that are only changed while another lock is held, such as the
// global lock of a Python interpreter. A variable passes for such a flag if a thread sets it to
// something else than 0, gives the other lock back, and later clears the flag, under a lock
// again and before any other thread changes it; and if several threads do so.
#ifndef HEISENBOX_LOCKS_H
#define HEISENBOX_LOCKS_H

#include "machine.h"
#include "map.h"

#define MOST_HELD 8

typedef struct {
  struct lock_word {
    uint64_t place, free_value;
    uint32_t holder;       // NOBODY while it is free
    uint32_t first_holder; // who held it when the run began, or NOBODY
    uint32_t taken_in;     // the critical section of the holder at that time
    uint32_t taker;        // the first thread that took it
    bool several;          // others took it as well
    bool flag, outlived;   // a plain variable, and one that stayed set after the other lock was given back
    bool guessed_again;    // the first change was not the taking, but the giving back
    bool no_lock;          // somebody else sets it free: rather a signal or a counter
  } *words;
  uint32_t word_count, word_cap;
  map_t word_index;

  struct holder {
    uint32_t count, set;
    uint32_t held[MOST_HELD];  // indices of words
    uint32_t atomic;       // how many of them are not flags
    uint32_t section;      // goes up when one of those is given back
  } holder[MAX_THREADS];

  struct lock_set {
    uint32_t count, word[MOST_HELD];
  } *sets;                 // every combination that a thread held; the first one is empty
  uint32_t set_count, set_cap;
  map_t set_index;
} locks_t;

void locks_init(locks_t *l);
void locks_free(locks_t *l);

// The same run begins once more. What was learnt about the words in the last one is still known.
void locks_begin(locks_t *l);

// The number of the set of locks that the thread holds.
static inline uint32_t locks_of(const locks_t *l, uint32_t thread) { return l->holder[thread].set; }
bool locks_overlap(const locks_t *l, uint32_t a, uint32_t b);

// The thread has changed the word at this place of the guest's memory.
void locks_change(locks_t *l, uint32_t thread, uint64_t place, const access_t *a);

// Whether the word is a lock, as far as is known now.
static inline bool is_lock(const struct lock_word *w) { return !w->no_lock && (!w->flag || (w->outlived && w->several)); }

#endif
