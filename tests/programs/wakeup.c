// The flag is checked without the lock, so the signal can come between the check and the wait.
#include <pthread.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static volatile int ready;

static void *produce(void *x) {
  ready = 1;
  pthread_cond_signal(&changed);
  return x;
}

static void *consume(void *x) {
  if (!ready) {
    pthread_mutex_lock(&lock);
    pthread_cond_wait(&changed, &lock);
    pthread_mutex_unlock(&lock);
  }
  return x;
}

int main(void) {
  pthread_t t[2];
  pthread_create(&t[0], NULL, consume, NULL);
  pthread_create(&t[1], NULL, produce, NULL);
  pthread_join(t[0], NULL);
  pthread_join(t[1], NULL);
}
