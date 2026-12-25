#include <pthread.h>
#include <stdio.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t filled = PTHREAD_COND_INITIALIZER;
static int items[8], used;

static int is_empty(void) {
  pthread_mutex_lock(&lock);
  int empty = used == 0;
  pthread_mutex_unlock(&lock);
  return empty;
}

static void push(int item) {
  pthread_mutex_lock(&lock);
  items[used++] = item;
  pthread_mutex_unlock(&lock);
  pthread_cond_signal(&filled);
}

static int pop(void) {
  if (is_empty()) {
    pthread_mutex_lock(&lock);
    pthread_cond_wait(&filled, &lock);
    pthread_mutex_unlock(&lock);
  }
  pthread_mutex_lock(&lock);
  int item = items[--used];
  pthread_mutex_unlock(&lock);
  return item;
}

static void *consume(void *unused) {
  printf("got %d\n", pop());
  return unused;
}

static void *produce(void *unused) {
  push(42);
  return unused;
}

int main(void) {
  pthread_t consumer, producer;
  pthread_create(&consumer, NULL, consume, NULL);
  pthread_create(&producer, NULL, produce, NULL);
  pthread_join(consumer, NULL);
  pthread_join(producer, NULL);
}
