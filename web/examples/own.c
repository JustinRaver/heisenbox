#include <assert.h>
#include <pthread.h>
#include <stdio.h>

// Your test: it fails when it exits with another code than 0,
// crashes, or hangs. Two or three threads are enough.

static int visits;

static void *visit(void *name) {
  (void)name;
  visits++;
  return NULL;
}

int main(void) {
  pthread_t a, b;
  pthread_create(&a, NULL, visit, "a");
  pthread_create(&b, NULL, visit, "b");
  pthread_join(a, NULL);
  pthread_join(b, NULL);
  printf("%d visits\n", visits);
  assert(visits == 2);
}
