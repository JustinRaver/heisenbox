// Each thread maps and unmaps memory all the time, and so it gets pages that the other one had before.
// They share nothing but the counter.
#include <pthread.h>
#include <stdlib.h>
#include <sys/mman.h>

enum { SIZE = 16384, WORDS = SIZE / sizeof(int) };
static int counter;

static void churn(int seed) {
  for (int i = 0; i < 20; i++) {
    int *p = mmap(NULL, SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    for (int k = 0; k < WORDS; k += 64) p[k] = seed + i;
    for (int k = 0; k < WORDS; k += 64)
      if (p[k] != seed + i) exit(3);
    munmap(p, SIZE);
  }
}

static void *count(void *unused) {
  churn(1);
  int now = counter;
  churn(2);
  counter = now + 1;
  churn(3);
  return unused;
}

int main(void) {
  pthread_t t[2];
  pthread_create(&t[0], NULL, count, NULL);
  pthread_create(&t[1], NULL, count, NULL);
  for (int i = 0; i < 2; i++) pthread_join(t[i], NULL);
  if (counter != 2) exit(1);
}
