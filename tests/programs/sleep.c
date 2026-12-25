// Waits for a fixed time instead of waiting for the result.
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

static volatile int answer;

static void *compute(void *x) {
  int sum = 0;
  for (int i = 0; i < 1000; i++) sum += i;
  answer = sum;
  return x;
}

int main(void) {
  pthread_t t;
  pthread_create(&t, NULL, compute, NULL);
  usleep(100000);
  printf("answer %d\n", answer);
  return answer != 499500;
}
