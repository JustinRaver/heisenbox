// Built in this directory:
// riscv64-linux-gnu-g++ -O1 -g -nostdlib -static -fno-exceptions -fno-rtti fields.cpp -o fieldscpp.elf
namespace shop {

struct Empty {};

class Thing {
 public:
  int weight;
  char color;
  virtual int price() const { return weight; }
};

struct Counter {
  long __value;
};

template <typename T>
struct Range {
  T first, last;
};

// `size` lies in the unused end of Thing.
class Box : public Thing, public Empty {
 public:
  char size;
  Counter uses;
  Range<short> range;
  static Box *latest;
  static int prices[3];
};

struct Shelf : virtual Thing {
  int length;
};

Box box;
Box *Box::latest;
int Box::prices[3] = {1, 2, 3};
Shelf shelf;
inline Range<int> shared;

int serve(int amount) {
  static Range<long> seen;
  seen.last += amount;
  shared.last += Box::prices[amount & 1];
  Box::latest = &box;
  return (int)seen.last + box.price();
}

}  // namespace shop

extern "C" void __cxa_pure_virtual() {}

extern "C" void _start() {
  for (;;) shop::box.weight = shop::serve(shop::box.weight);
}
