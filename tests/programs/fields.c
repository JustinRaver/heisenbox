// Two threads write to neighbouring fields. A third one needs only the first of them.
#include <pthread.h>
#include <stdlib.h>

static struct { int data, done; } s;

static void *put_data(void *unused) {
  s.data = 42;
  return unused;
}

static void *put_done(void *unused) {
  s.done = 1;
  return unused;
}

static void *use(void *unused) {
  if (s.data != 42) exit(1);
  return unused;
}

int main(void) {
  pthread_t t[3];
  pthread_create(&t[0], NULL, put_data, NULL);
  pthread_create(&t[1], NULL, put_done, NULL);
  pthread_create(&t[2], NULL, use, NULL);
  for (int i = 0; i < 3; i++) pthread_join(t[i], NULL);
}
