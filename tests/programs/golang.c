// The accounts of library.c in a program that looks like one of Go. Go can be installed anywhere. What belongs
// to its library can only be seen from the file of runtime.main, which every Go program contains.
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int balance = 100;

static void *customer(void *amount);

#line 100 "/opt/anywhere/1.26/src/sync/atomic/value.go"
__attribute__((noinline)) static int library_get(void) {
  pthread_mutex_lock(&lock);
  int value = balance;
  pthread_mutex_unlock(&lock);
  return value;
}

__attribute__((noinline)) static void library_set(int value) {
  pthread_mutex_lock(&lock);
  balance = value;
  pthread_mutex_unlock(&lock);
}

#line 150 "/opt/anywhere/1.26/src/runtime/proc.go"
__attribute__((noinline)) void runtime_main(void) __asm__("runtime.main");
void runtime_main(void) {
  static int amounts[] = {30, 50};
  pthread_t t[2];
  for (int i = 0; i < 2; i++) pthread_create(&t[i], NULL, customer, &amounts[i]);
  for (int i = 0; i < 2; i++) pthread_join(t[i], NULL);
}

#line 10 "/opt/anywhere/work/shop.go"
static void *customer(void *amount) {
  int before = library_get();
  library_set(before - *(int *)amount);
  return NULL;
}

int main(void) {
  runtime_main();
  return balance != 20;
}
