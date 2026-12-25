#include <pthread.h>
#include <stdlib.h>

typedef struct {
  long size, copy_of_size;
} entry_t;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static entry_t *cached;

static entry_t *make_entry(long size) {
  entry_t *e = malloc(sizeof *e);
  e->size = e->copy_of_size = size;
  return e;
}

static void drop(entry_t *e) {
  e->size = -1;
  free(e);
}

static void *replace(void *unused) {
  entry_t *fresh = make_entry(2);
  pthread_mutex_lock(&lock);
  entry_t *old = cached;
  cached = fresh;
  pthread_mutex_unlock(&lock);
  drop(old);
  return unused;
}

static void *look_up(void *unused) {
  pthread_mutex_lock(&lock);
  entry_t *e = cached;
  pthread_mutex_unlock(&lock);
  if (e->size != e->copy_of_size) abort();
  return unused;
}

int main(void) {
  pthread_t reader, writer;
  cached = make_entry(1);
  pthread_create(&reader, NULL, look_up, NULL);
  pthread_create(&writer, NULL, replace, NULL);
  pthread_join(reader, NULL);
  pthread_join(writer, NULL);
}
