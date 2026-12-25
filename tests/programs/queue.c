// A correct program: producers and consumers with a bounded queue. Nothing may be found here.
#include <pthread.h>
#include <stdlib.h>

enum { ITEMS = 6, ROOM = 2, PRODUCERS = 2 };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static int queue[ROOM], used, sum;

static void *produce(void *x) {
  for (int i = 1; i <= ITEMS; i++) {
    pthread_mutex_lock(&lock);
    while (used == ROOM) pthread_cond_wait(&changed, &lock);
    queue[used++] = i;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
  }
  return x;
}

static void *consume(void *x) {
  for (int i = 0; i < ITEMS; i++) {
    pthread_mutex_lock(&lock);
    while (!used) pthread_cond_wait(&changed, &lock);
    sum += queue[--used];
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
  }
  return x;
}

int main(void) {
  pthread_t t[2 * PRODUCERS];
  for (int i = 0; i < 2 * PRODUCERS; i++) pthread_create(&t[i], NULL, i % 2 ? consume : produce, NULL);
  for (int i = 0; i < 2 * PRODUCERS; i++) pthread_join(t[i], NULL);
  if (sum != PRODUCERS * ITEMS * (ITEMS + 1) / 2) abort();
}
