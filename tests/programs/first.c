// Whoever comes first makes the block. Both would get the same address for it.
#include <pthread.h>
#include <stdlib.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int *box;

static void offer(int value) {
  pthread_mutex_lock(&lock);
  if (!box) {
    box = calloc(4, sizeof *box);
    *box = value;
  }
  pthread_mutex_unlock(&lock);
}

static void *one(void *x) {
  offer(1);
  return x;
}

static void *two(void *x) {
  offer(2);
  return x;
}

int main(void) {
  pthread_t t[2];
  pthread_create(&t[0], NULL, one, NULL);
  pthread_create(&t[1], NULL, two, NULL);
  pthread_join(t[0], NULL);
  pthread_join(t[1], NULL);
  return *box != 1;
}
