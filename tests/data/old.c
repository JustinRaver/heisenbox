// Built in this directory: riscv64-linux-gnu-gcc -O1 -gdwarf-4 -nostdlib -static old.c -o dwarf4.elf
int results[8];

static inline int twice(int x) {
  return x + x;
}

__attribute__((noinline)) int fill(int seed) {
  for (int i = 0; i < 8; i++)
    results[i] = twice(seed + i);
  return results[7];
}

void _start(void) {
  fill(3);
  for (;;) {
  }
}
