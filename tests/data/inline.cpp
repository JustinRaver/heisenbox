// Built in this directory: riscv64-linux-gnu-g++ -O2 -g -nostdlib -static inline.cpp -o inlinecpp.elf
volatile long source = 3, sink;

namespace shop {

template <typename T>
inline __attribute__((always_inline)) T larger(T a, T b) {
  return a < b ? b : a;
}

struct Till {
  long total;
  __attribute__((always_inline)) void add(long amount) {
    total = larger(total + amount, amount);
    sink = total;
  }
};

__attribute__((noinline)) long serve(Till &till) {
  till.add(source);
  till.add(source + 1);
  return till.total;
}

}

extern "C" void _start() {
  shop::Till till{source};
  sink = shop::serve(till);
  for (;;) sink = 0;
}
