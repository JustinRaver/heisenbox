// Checks the hash table, and that small numbers do not collide in the mixing function.
//
//   build/map_test
#include <stdio.h>

#include "../src/coverage.h"

static int checks, failed;

static void check(bool ok, const char *what) {
  checks++;
  if (!ok) printf("FAIL %s\n", what), failed++;
}

// Counts how many of these pairs get a value that an earlier pair has got.
static uint32_t collisions(uint64_t first_step, uint64_t second_step) {
  map_t known = {0};
  uint32_t count = 0;
  for (uint64_t a = 0; a < 700; a++)
    for (uint64_t b = 0; b < 700; b++) count += (*map_put(&known, mix(a * first_step, b * second_step)))++ > 0;
  free(known.entries);
  return count;
}

static void values_are_kept(void) {
  map_t m = {0};
  bool right = true;
  check(!map_get(&m, 5), "an empty table has nothing");
  for (uint32_t i = 0; i < 50000; i++) *map_put(&m, i) = i + 7;
  for (uint32_t i = 0; i < 50000; i++) right &= map_get(&m, i) && *map_get(&m, i) == i + 7;
  check(right && m.used == 50000, "all values are there, also that of 0");
  check(!map_get(&m, 50000), "a key that was never put in");
  map_clear(&m);
  check(!map_get(&m, 3) && !m.used, "nothing is left after clearing");
  free(m.entries);
}

// Two instructions that stand next to each other must not share an entry systematically.
static void meetings_are_apart(void) {
  uint32_t same = 0;
  for (uint32_t second = 0; second < 1000; second += 2)
    for (int how = 0; how < MEETINGS; how++)
      same += coverage_index(9, second, (enum meeting)how, true) == coverage_index(9, second + 1, (enum meeting)how, false);
  check(same < 5, "held and not held at neighbours");
}

int main(void) {
  check(!collisions(1, 1), "small numbers");
  check(!collisions(1, 16), "a number and an address");
  check(!collisions(1ull << 32, 1), "a number in the upper half");
  values_are_kept();
  meetings_are_apart();
  printf("map: %d checks, %d failed\n", checks, failed);
  return failed != 0;
}
