// A thread asks a question and looks for the answer in a loop. The other one looks only once
// whether there is a question.
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>

static atomic_int asked, answered;

static void *ask(void *unused) {
  atomic_store(&asked, 1);
  while (!atomic_load(&answered)) sched_yield();
  return unused;
}

static void *answer(void *unused) {
  if (atomic_load(&asked)) atomic_store(&answered, 1);
  return unused;
}

int main(void) {
  pthread_t t[2];
  pthread_create(&t[0], NULL, ask, NULL);
  pthread_create(&t[1], NULL, answer, NULL);
  pthread_join(t[0], NULL);
  pthread_join(t[1], NULL);
}
