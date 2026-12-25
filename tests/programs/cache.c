// A reader looks up an entry and uses it after the lock is released. Meanwhile another thread
// can replace the entry and free it.
#include <pthread.h>
#include <stdlib.h>

typedef struct {
  volatile long size, copy_of_size;
} entry_t;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static entry_t *cached;

static entry_t *make_entry(long size) {
  entry_t *e = malloc(sizeof *e);
  e->size = e->copy_of_size = size;
  return e;
}

// Ends with a jump to free instead of a call, if the compiler optimizes.
__attribute__((noinline)) static void drop(entry_t *e) {
  e->size = -1;
  free(e);
}

static void *replace(void *x) {
  entry_t *fresh = make_entry(2);
  pthread_mutex_lock(&lock);
  entry_t *old = cached;
  cached = fresh;
  pthread_mutex_unlock(&lock);
  drop(old);
  return x;
}

static void *look_up(void *x) {
  pthread_mutex_lock(&lock);
  entry_t *e = cached;
  pthread_mutex_unlock(&lock);
  if (e->size != e->copy_of_size) abort();
  return x;
}

int main(void) {
  pthread_t t[2];
  cached = make_entry(1);
  pthread_create(&t[0], NULL, look_up, NULL);
  pthread_create(&t[1], NULL, replace, NULL);
  pthread_join(t[0], NULL);
  pthread_join(t[1], NULL);
}
