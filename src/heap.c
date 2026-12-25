#include "heap.h"

#include <stdlib.h>
#include <string.h>

#define MOST_BLOCKS (1u << 18)

enum allocator allocator_named(const char *function) {
  static const struct {
    const char *name;
    enum allocator kind;
  } known[] = {
      {"malloc", ALLOCATES}, {"valloc", ALLOCATES}, {"calloc", ALLOCATES_ARRAY}, {"aligned_alloc", ALLOCATES_ALIGNED},
      {"memalign", ALLOCATES_ALIGNED}, {"posix_memalign", ALLOCATES_TO}, {"realloc", REALLOCATES},
      {"reallocarray", REALLOCATES_ARRAY}, {"free", FREES}, {"cfree", FREES}};
  static const char *const prefixes[] = {"__libc_", "__", "je_", "mi_", "tc_"};
  if (!function) return NO_ALLOCATOR;
  for (size_t i = 0; i < sizeof prefixes / sizeof *prefixes; i++) {
    size_t length = strlen(prefixes[i]);
    if (strncmp(function, prefixes[i], length)) continue;
    function += length;
    break;
  }
  for (size_t i = 0; i < sizeof known / sizeof *known; i++)
    if (!strcmp(function, known[i].name)) return known[i].kind;
  return NO_ALLOCATOR;
}

static uint64_t block_key(int32_t process, uint64_t start) { return mix((uint32_t)process, start); }

static void set_free(heap_t *h, uint64_t start, const allocation_t *a, int32_t process, uint32_t thread, uint64_t now) {
  const uint32_t *at = map_get(&h->by_start, block_key(process, start));
  if (!at || h->blocks[*at - 1].freed != NEVER) return;
  block_t *b = &h->blocks[*at - 1];
  b->freed = now;
  b->freer = thread;
  b->freed_at = a->at;
}

static void add(heap_t *h, block_t block) {
  if (h->count == MOST_BLOCKS) return;
  if (h->count == h->cap) {
    h->cap = h->cap ? h->cap * 2 : 1024;
    h->blocks = realloc(h->blocks, h->cap * sizeof *h->blocks);
    if (!h->blocks) abort();
  }
  h->blocks[h->count++] = block;
  *map_put(&h->by_start, block_key(block.process, block.start)) = h->count;
}

void heap_call(heap_t *h, const allocation_t *a, int32_t process, uint32_t thread, uint64_t now) {
  if (a->kind == FREES) set_free(h, a->arg[0], a, process, thread, now);
}

void heap_return(heap_t *h, machine_t *m, const allocation_t *a, uint64_t result, int32_t process, uint32_t thread, uint64_t now) {
  uint64_t size = a->arg[0];
  if (a->kind == FREES || a->kind == NO_ALLOCATOR) return;
  if (a->kind == ALLOCATES_ARRAY) size = a->arg[0] * a->arg[1];
  if (a->kind == ALLOCATES_ALIGNED || a->kind == REALLOCATES) size = a->arg[1];
  if (a->kind == REALLOCATES_ARRAY) size = a->arg[1] * a->arg[2];
  if (a->kind == ALLOCATES_TO) {
    size = a->arg[2];
    if (result || !cpu_peek(&m->cpu, m->cpu.satp, a->arg[0], &result, 8)) return;
  }
  if (!result) return;
  if (a->kind == REALLOCATES || a->kind == REALLOCATES_ARRAY) set_free(h, a->arg[0], a, process, thread, now);
  add(h, (block_t){.start = result, .size = size, .made = now, .freed = NEVER, .process = process, .maker = thread, .made_at = a->at});
}

const block_t *heap_find(const heap_t *h, int32_t process, uint64_t address, uint64_t when) {
  for (uint32_t i = h->count; i-- > 0;) {
    const block_t *b = &h->blocks[i];
    if (b->process == process && b->made <= when && address >= b->start && address - b->start < b->size) return b;
  }
  return NULL;
}

void heap_free(heap_t *h) { free(h->blocks), free(h->by_start.entries); }
