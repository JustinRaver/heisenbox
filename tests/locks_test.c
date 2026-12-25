// Feeds changes of memory to the recognition of locks and asks which threads hold a common one.
//
//   build/locks_test
#include <stdio.h>

#include "../src/locks.h"

static locks_t l;
static int checks, failed;

static void check(bool ok, const char *what) {
  checks++;
  if (!ok) printf("FAIL %s\n", what), failed++;
}

static void change(uint32_t thread, uint64_t place, uint64_t old, uint64_t value, enum access_kind kind) {
  locks_change(&l, thread, place, &(access_t){.old = old, .value = value, .size = 4, .kind = kind});
}
static void swap(uint32_t thread, uint64_t place, uint64_t old, uint64_t value) { change(thread, place, old, value, ACCESS_ATOMIC); }
static void store(uint32_t thread, uint64_t place, uint64_t old, uint64_t value) { change(thread, place, old, value, ACCESS_WRITE); }

enum { A = 1, B = 2, MUTEX = 0x1000, OTHER = 0x2000, FLAG = 0x3000 };

static void lock(uint32_t thread, uint64_t place) { swap(thread, place, 0, 1); }
static void unlock(uint32_t thread, uint64_t place) { store(thread, place, 1, 0); }

static void begin(void) {
  locks_free(&l);
  locks_init(&l);
  locks_begin(&l);
}

static void a_mutex(void) {
  begin();
  lock(A, MUTEX);
  uint32_t a = locks_of(&l, A);
  lock(A, OTHER);
  uint32_t both = locks_of(&l, A);
  unlock(A, MUTEX);
  uint32_t other = locks_of(&l, A);
  unlock(A, OTHER);
  check(locks_of(&l, A) == 0, "nothing is held after both are given back");
  lock(B, MUTEX);
  uint32_t b = locks_of(&l, B);
  check(locks_overlap(&l, a, b), "two threads with the same mutex");
  check(locks_overlap(&l, both, b), "one of two mutexes is the same");
  check(!locks_overlap(&l, other, b), "different mutexes");
  check(!locks_overlap(&l, 0, b), "no mutex");
}

static void a_waiter_marks_the_mutex(void) {
  begin();
  lock(A, MUTEX);
  uint32_t a = locks_of(&l, A);
  swap(B, MUTEX, 1, 2);
  check(locks_of(&l, A) == a && a, "the holder still has it");
  store(A, MUTEX, 2, 0);
  swap(B, MUTEX, 0, 2);
  check(locks_overlap(&l, a, locks_of(&l, B)), "the waiter gets the same mutex");
}

static void held_from_the_beginning(void) {
  uint32_t a, b;
  begin();
  for (int run = 0; run < 2; run++) {
    if (run) locks_begin(&l);
    a = locks_of(&l, A);
    swap(A, MUTEX, 1, 0);
    lock(B, MUTEX);
    b = locks_of(&l, B);
    unlock(B, MUTEX);
  }
  check(a && locks_overlap(&l, a, b), "the second run knows that A had it at the start");
}

static void a_signal_is_no_lock(void) {
  begin();
  for (int i = 0; i < 3; i++) swap(A, MUTEX, 0, 1), swap(B, MUTEX, 1, 0);
  locks_begin(&l);
  swap(A, MUTEX, 0, 1);
  check(locks_of(&l, A) == 0, "one thread sets it, the other one clears it");
}

// Sets the flag under the mutex like a thread that enters, or clears it like one that leaves.
static void turn(uint32_t thread, uint64_t old, uint64_t value) {
  lock(thread, MUTEX);
  store(thread, FLAG, old, value);
  unlock(thread, MUTEX);
}

static void a_flag_under_a_mutex(void) {
  uint32_t a, b;
  begin();
  for (int run = 0; run < 2; run++) {
    if (run) locks_begin(&l);
    turn(A, 0, 1);
    a = locks_of(&l, A);
    turn(A, 1, 0);
    turn(B, 0, 1);
    b = locks_of(&l, B);
    turn(B, 1, 0);
  }
  check(a && locks_overlap(&l, a, b), "a busy flag is a lock");
}

static void a_flag_held_from_the_beginning(void) {
  uint32_t a, b;
  begin();
  for (int run = 0; run < 2; run++) {
    if (run) locks_begin(&l);
    a = locks_of(&l, A);
    turn(A, 1, 0);
    turn(B, 0, 1);
    b = locks_of(&l, B);
    turn(B, 1, 0);
    turn(A, 0, 1);
  }
  check(a && locks_overlap(&l, a, b), "a busy flag that A had at the start");
}

static void a_counter_is_no_lock(void) {
  uint32_t a;
  begin();
  for (int run = 0; run < 2; run++) {
    if (run) locks_begin(&l);
    turn(A, 0, 1);
    a = locks_of(&l, A);
    turn(B, 1, 2);
    turn(B, 2, 1);
    turn(A, 1, 0);
  }
  check(!a, "another thread counts on");
}

static void data_under_a_mutex_is_no_lock(void) {
  uint32_t inside;
  begin();
  for (int run = 0; run < 2; run++) {
    if (run) locks_begin(&l);
    lock(A, MUTEX);
    store(A, FLAG, 0, 1);
    inside = locks_of(&l, A);
    store(A, FLAG, 1, 0);
    unlock(A, MUTEX);
  }
  lock(A, MUTEX);
  check(inside == locks_of(&l, A), "a value that comes back within one critical section");
}

int main(void) {
  a_mutex();
  a_waiter_marks_the_mutex();
  held_from_the_beginning();
  a_signal_is_no_lock();
  a_flag_under_a_mutex();
  a_flag_held_from_the_beginning();
  a_counter_is_no_lock();
  data_under_a_mutex_is_no_lock();
  printf("locks: %d checks, %d failed\n", checks, failed);
  return failed != 0;
}
