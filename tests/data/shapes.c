// Built in this directory: riscv64-linux-gnu-gcc -O1 -g -nostdlib -static shapes.c shapes.S -o shapes.elf
long counter = 7;
int table[64];
static char hidden[24] = "x";

__attribute__((noinline)) static long square(long x) {
  return x * x;
}

__attribute__((noinline)) long sum_table(int n) {
  long sum = 0;
  for (int i = 0; i < n; i++)
    sum += table[i] + hidden[i % 24];
  return sum;
}

void _start(void) {
  counter = square(counter) + sum_table(64);
  for (;;) {
  }
}
