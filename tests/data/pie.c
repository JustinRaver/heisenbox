// Built in this directory: riscv64-linux-gnu-gcc -O1 -g -fPIE -static-pie -nostdlib pie.c -o pie.elf
int values[16];

__attribute__((noinline)) int largest_value(void) {
  int largest = 0;
  for (int i = 0; i < 16; i++)
    if (values[i] > largest) largest = values[i];
  return largest;
}

void _start(void) {
  values[3] = largest_value() + 1;
  for (;;) {
  }
}
