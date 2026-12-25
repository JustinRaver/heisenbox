// Two threads read a balance, subtract and write it back. One update can get lost.
#include <pthread.h>
#include <stdio.h>

static int balance = 100;

static void *spend(void *amount) {
  int before = balance;
  balance = before - *(int *)amount;
  return NULL;
}

int main(void) {
  pthread_t t[2];
  int amount[2] = {30, 50};
  for (int i = 0; i < 2; i++) pthread_create(&t[i], NULL, spend, &amount[i]);
  for (int i = 0; i < 2; i++) pthread_join(t[i], NULL);
  printf("balance %d\n", balance);
  return balance != 20;
}
