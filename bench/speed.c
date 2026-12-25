// Something of everything: sorts, prints, hashes, and divides. The argument tells how often.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static int compare(const void *a, const void *b) {
  uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
  return x < y ? -1 : x > y;
}

int main(int argc, char **argv) {
  enum { COUNT = 200000, DIVISIONS = 2000000 };
  static uint32_t number[COUNT];
  static char text[1 << 20];
  uint64_t result = 0;
  uint32_t random = 1;
  for (int round = argc > 1 ? atoi(argv[1]) : 1; round > 0; round--) {
    for (int i = 0; i < COUNT; i++) {
      random ^= random << 13, random ^= random >> 17, random ^= random << 5;
      number[i] = random;
    }
    qsort(number, COUNT, sizeof *number, compare);
    for (size_t i = 0; i + 12 < sizeof text; i += 11) snprintf(text + i, 12, "%010u", number[i % COUNT]);
    uint64_t hash = 14695981039346656037u;
    for (size_t i = 0; i < sizeof text; i++) hash = (hash ^ (uint8_t)text[i]) * 1099511628211u;
    double sum = 0;
    for (int i = 1; i <= DIVISIONS; i++) sum += 1.0 / ((double)i * i);
    result += hash + (uint64_t)(sum * 1e9);
  }
  printf("%llu\n", (unsigned long long)result);
}
