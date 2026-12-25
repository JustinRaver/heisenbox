// Tells what is new about a run. Two things count: which instructions of different threads
// touched the same memory right after each other, and which code was executed at all.
#ifndef HEISENBOX_COVERAGE_H
#define HEISENBOX_COVERAGE_H

#include "cpu.h"
#include "map.h"

#define COVER_SIZE (1u << 16)
#define MOST_NEW_CODE 512

typedef struct {
  uint64_t place;         // a piece of memory, or the kernel
  uint32_t run;           // entries of earlier runs do not count
  uint32_t writer, written_at, reader, read_at;
} touch_t;

typedef struct {
  uint8_t *counts;        // how often each pair of instructions met in this run, by hash
  touch_t *touches;       // who touched what last, by hash of the place
  uint32_t run, last;     // the thread that touched anything last

  const map_t *known;     // code that was executed before, by code_key()
  struct {
    uint64_t key;
    const code_page_t *page;  // may hold another one by now
    uint32_t pfn, slot;
  } code[MOST_NEW_CODE];  // what this run executed besides
  uint32_t code_count;
  bool too_much_code;     // there was more
} coverage_t;

// Where `counts` has the meetings of two instructions of different threads: the second one read
// what the first one had written, or wrote over it, or wrote over what the first one had read.
// Meetings count separately if the second thread was held right before its instruction.
enum meeting { READ_WRITTEN, WROTE_OVER_WRITTEN, WROTE_OVER_READ, MEETINGS };
static inline uint32_t coverage_index(uint32_t first, uint32_t second, enum meeting how, bool held) {
  return (uint32_t)mix((uint64_t)first << 32 | second, (uint64_t)how * 2 + held) & (COVER_SIZE - 1);
}

static inline uint64_t code_key(const code_page_t *page, uint32_t slot) { return mix(page->identity, slot); }

void coverage_init(coverage_t *v, const map_t *known);
void coverage_begin(coverage_t *v);
void coverage_touch(coverage_t *v, uint64_t place, uint32_t thread, uint32_t point, bool writes);

// A slot of user code is decoded, which happens when it is executed for the first time.
void coverage_code(coverage_t *v, code_page_t *page, uint32_t slot);

// Lets the next run find the new code new again, so that no run depends on those before it.
void coverage_end(coverage_t *v, cpu_t *c);

// How often counts only roughly: once, twice, three times, up to 7, 15, 31, 127, or more.
static inline uint8_t coverage_bucket(uint8_t count) {
  return count < 4 ? (uint8_t)(count ? 1 << (count - 1) : 0) : count < 8 ? 8 : count < 16 ? 16 : count < 32 ? 32 : count < 128 ? 64 : 128;
}

#endif
