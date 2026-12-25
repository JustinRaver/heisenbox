// Two counters share eight bytes, and nothing protects them. The main thread looks at both at once.
#include <assert.h>
#include <pthread.h>
#include <stdint.h>

struct {
  volatile int head, tail;
} __attribute__((aligned(8))) queue;

static void *move(void *unused) {
  for (int i = 0; i < 4; i++) {
    queue.head++;
    queue.tail++;
  }
  return unused;
}

int main(void) {
  pthread_t thread;
  pthread_create(&thread, NULL, move, NULL);
  uint64_t before = *(volatile uint64_t *)&queue;
  uint64_t after = *(volatile uint64_t *)&queue;
  assert(before == after);
  return pthread_join(thread, NULL);
}
