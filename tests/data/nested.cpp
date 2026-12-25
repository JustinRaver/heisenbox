// Built in this directory:
// riscv64-linux-gnu-g++ -O1 -g -nostdlib -static -fno-exceptions -fno-rtti nested.cpp -o cpp.elf
namespace outer {
namespace inner {

struct Box {
  static int live;
  int value;
  Box(int v);
  ~Box();
  int get() const;
};

int Box::live;

__attribute__((noinline)) Box::Box(int v) : value(v) {
  live++;
}

__attribute__((noinline)) Box::~Box() {
  live--;
}

__attribute__((noinline)) int Box::get() const {
  return value;
}

template <typename T>
struct Holder {
  __attribute__((noinline)) T twice(T x) {
    return x + x;
  }
};

__attribute__((noinline)) static int helper(int x) {
  return x ^ 5;
}

}  // namespace inner
}  // namespace outer

template <typename T>
__attribute__((noinline)) T largest(T a, T b) {
  return a > b ? a : b;
}

extern "C" void _start() {
  volatile int seed = 3;
  outer::inner::Box box(seed);
  outer::inner::Holder<long> holder;
  seed = outer::inner::helper(box.get() + (int)holder.twice(seed) + largest<int>(seed, 4));
  for (;;) {
    if (seed == 12345) break;
  }
}
