// The accounts of counter.c once more, but the threads start in a library that has debug
// information, and the lock comes from there as well. The lines of the library say where.
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct {
  void (*work)(int);
  int amount;
} job_t;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int balance = 100;

#line 100 "/usr/src/library/thread.c"
__attribute__((noinline)) static int library_get(void) {
  pthread_mutex_lock(&lock);
  int value = balance;
  pthread_mutex_unlock(&lock);
  return value;
}

__attribute__((noinline)) static void library_set(int value) {
  pthread_mutex_lock(&lock);
  balance = value;
  pthread_mutex_unlock(&lock);
}

static void *library_start(void *x) {
  job_t *job = x;
  job->work(job->amount);
  return NULL;
}
#line 35 "library.c"

__attribute__((noinline)) static void spend(int amount) {
  int before = library_get();
  library_set(before - amount);
  if (before < 0) abort();
}

int main(void) {
  pthread_t t[2];
  job_t jobs[] = {{spend, 30}, {spend, 50}};
  for (int i = 0; i < 2; i++) pthread_create(&t[i], NULL, library_start, &jobs[i]);
  for (int i = 0; i < 2; i++) pthread_join(t[i], NULL);
  printf("balance %d\n", balance);
  return balance != 20;
}
