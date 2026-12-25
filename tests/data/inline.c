// Built in this directory: riscv64-linux-gnu-gcc -O2 -g -nostdlib -static inline.c -o inline5.elf
// and with -gdwarf-4 as inline4.elf.
volatile long source = 3, sink;

static inline __attribute__((always_inline)) long twice(long x) {
  sink = x;
  return x * 2;
}

static inline __attribute__((always_inline)) long sum(long x) {
  return twice(x) + source;
}

// The unlikely branch is moved away from the rest, so this function has its code in two places.
static inline __attribute__((always_inline)) long entry(long x) {
  if (__builtin_expect(x < 0, 0)) {
    sink = 100;
    sink = twice(x);
  }
  return sum(x) * 7;
}

__attribute__((noinline)) long run(long x) {
  long first = entry(x);
  long second = entry(first + source);
  return first + second;
}

void _start(void) {
  sink = run(source);
  for (;;) sink = 0;
}
