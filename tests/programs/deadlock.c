// Two threads take two locks in opposite order.
#include <pthread.h>

static pthread_mutex_t left = PTHREAD_MUTEX_INITIALIZER, right = PTHREAD_MUTEX_INITIALIZER;
static int moved;

static void *move_right(void *x) {
  pthread_mutex_lock(&left);
  pthread_mutex_lock(&right);
  moved++;
  pthread_mutex_unlock(&right);
  pthread_mutex_unlock(&left);
  return x;
}

static void *move_left(void *x) {
  pthread_mutex_lock(&right);
  pthread_mutex_lock(&left);
  moved--;
  pthread_mutex_unlock(&left);
  pthread_mutex_unlock(&right);
  return x;
}

int main(void) {
  pthread_t t[2];
  pthread_create(&t[0], NULL, move_right, NULL);
  pthread_create(&t[1], NULL, move_left, NULL);
  pthread_join(t[0], NULL);
  pthread_join(t[1], NULL);
}
