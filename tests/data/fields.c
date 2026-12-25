// Built in this directory:
// riscv64-linux-gnu-gcc -O1 -gdwarf-4 -nostdlib -static fields.c -o fields4.elf
// uvx --from ziglang python-zig cc -target riscv64-linux-musl -O1 -g -nostdlib -static -ffile-prefix-map="$PWD=." fields.c -o fields5.elf
typedef struct {
  short x, y;
} point_t;
typedef point_t corner_t;
typedef const corner_t fixed_t;

struct item {
  int id;
  point_t at;
  long value;
};

struct lock {
  union {
    int __words[4];
    long __longs[2];
  } __state;
};

struct shop {
  char open;
  struct item items[3];                      // 8
  volatile fixed_t corners[2];               // 56
  int grid[3][4];                            // 64
  union { int number; float real; } price;   // 112
  union { int left; char bytes[4]; };        // 116
  struct { int width; struct { short depth, height; }; };  // 120
  unsigned kind : 3, state : 9;              // 128
  char behind;                               // 130
  _Atomic int visitors;                      // 132
  struct lock lock;                          // 136
  const char name[8];                        // 152
  struct item *best;                         // 160
  struct shop *volatile next;                // 168
};

struct shop shop = {.name = "corner"};
volatile int plain;
int matrix[2][3][2];
corner_t corner;
extern int samples[];
int samples[4] = {1, 2, 3, 4};
struct { int length; char text[]; } message = {3, "abc"};

// The compiler may take this one apart.
static struct { long total; int count, last; } sums;

__attribute__((noinline)) long add(int amount) {
  static struct { int calls; point_t most; } counter;
  counter.calls++;
  if (amount > counter.most.x) counter.most.x = (short)amount;
  if (counter.calls > 100) counter.most.y++;
  sums.total += amount;
  sums.count++;
  sums.last = amount;
  return sums.total + sums.count + sums.last + counter.most.x + counter.most.y;
}

void _start(void) {
  for (;;) {
    plain = (int)add(plain);
    shop.grid[plain & 1][2] = matrix[1][plain & 1][0] + samples[plain & 3] + message.text[0];
    shop.best = &shop.items[corner.x & 1];
  }
}
