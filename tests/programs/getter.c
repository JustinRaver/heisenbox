// The same instruction reads three variables. Two threads count items without a lock.
#include <pthread.h>
#include <stdio.h>

static int errors, items, limit;

__attribute__((noinline)) static int get(const int *p) { return *p; }

static void *count(void *unused) {
  int now = items;
  items = now + 1;
  return unused;
}

static void *configure(void *unused) {
  limit = 50;
  errors = 0;
  return unused;
}

int main(void) {
  pthread_t t[3];
  pthread_create(&t[0], NULL, count, NULL);
  pthread_create(&t[1], NULL, count, NULL);
  pthread_create(&t[2], NULL, configure, NULL);
  for (int i = 0; i < 3; i++) pthread_join(t[i], NULL);
  int found = get(&items);
  if (found != 2) {
    printf("%d of %d\n", found, get(&limit));
    return 1;
  }
  return get(&errors);
}
