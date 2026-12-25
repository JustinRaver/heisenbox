// The threads that count work on the stack of their maker. That lies where another thread had its
// stack and where a block was allocated and freed before.
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

static void *count(void *place) {
  int *items = place, now = *items;
  *items = now + 1;
  return NULL;
}

static void *nothing(void *unused) { return unused; }

static void *own(void *unused) {
  int items = 0;
  pthread_t t[2];
  pthread_create(&t[0], NULL, count, &items);
  pthread_create(&t[1], NULL, count, &items);
  for (int i = 0; i < 2; i++) pthread_join(t[i], NULL);
  if (items != 2) exit(1);
  return unused;
}

int main(void) {
  enum { SIZE = 1003500 };
  pthread_t t;
  pthread_create(&t, NULL, nothing, NULL);
  pthread_join(t, NULL);
  char *block = malloc(SIZE);
  memset(block, 1, SIZE);
  __asm__ volatile("" : : "r"(block) : "memory");
  free(block);
  pthread_create(&t, NULL, own, NULL);
  pthread_join(t, NULL);
}
