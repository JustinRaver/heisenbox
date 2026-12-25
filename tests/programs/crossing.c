// Two threads use an instruction that spans two pages of code. A correct program: it is here
// because such instructions are easy to get wrong in an emulator.
#include <pthread.h>
#include <stdlib.h>

void add_across(int *to, int n);
__asm__(".text\n"
        ".balign 4096\n"
        ".skip 4094\n"
        ".globl add_across\n"
        "add_across: amoadd.w zero, a1, (a0)\n"
        "ret\n");

static int sum;

static void *count(void *x) {
  for (int i = 0; i < 20; i++) add_across(&sum, 1);
  return x;
}

int main(void) {
  pthread_t t[2];
  for (int i = 0; i < 2; i++) pthread_create(&t[i], NULL, count, NULL);
  for (int i = 0; i < 2; i++) pthread_join(t[i], NULL);
  if (sum != 40) abort();
}
