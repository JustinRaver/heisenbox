// To fail takes a hundred times as long as to pass, as in a language that has to load much to
// describe an error.
#include <pthread.h>

static volatile int counter;

static void *add(void *unused) {
  int before = counter;
  counter = before + 1;
  return unused;
}

static void describe(void) {
  for (volatile int i = 0; i < 80000000; i++) {}
}

int main(void) {
  pthread_t t[2];
  pthread_create(&t[0], NULL, add, NULL);
  pthread_create(&t[1], NULL, add, NULL);
  pthread_join(t[0], NULL);
  pthread_join(t[1], NULL);
  if (counter == 2) return 0;
  describe();
  return 1;
}
