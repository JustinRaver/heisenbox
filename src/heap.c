#include "heap.h"

#include <stdlib.h>
#include <string.h>

#define MOST_BLOCKS (1u << 18)

static bool one_of(const char *function, const char *const *names, size_t count, bool as_prefix) {
  for (size_t i = 0; i < count; i++)
    if (as_prefix ? !strncmp(function, names[i], strlen(names[i])) : !strcmp(function, names[i])) return true;
  return false;
}
#define COUNT(list) (sizeof list / sizeof *list)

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
  for (size_t i = 0; i < COUNT(prefixes); i++) {
    size_t length = strlen(prefixes[i]);
    if (strncmp(function, prefixes[i], length)) continue;
    function += length;
    break;
  }
  for (size_t i = 0; i < COUNT(known); i++)
    if (!strcmp(function, known[i].name)) return known[i].kind;
  return NO_ALLOCATOR;
}

// Those of glibc and musl. Some run when a thread ends, without a call to malloc or free.
bool allocator_part(const char *function) {
  static const char *const beginnings[] = {"tcache_", "arena_", "_int_", "__malloc_", "ptmalloc_", "alloc_", "heap_trim", "malloc_consolidate"};
  static const char *const names[] = {"sysmalloc", "systrim", "munmap_chunk", "mremap_chunk", "unlink_chunk", "new_heap", "get_free_list",
                                      "detach_arena", "nontrivial_free", "free_group", "try_avail", "get_meta", "enframe", "__bin_chunk"};
  return function && (allocator_named(function) || one_of(function, beginnings, COUNT(beginnings), true) || one_of(function, names, COUNT(names), false));
}

// ---- who has which memory ----

void heap_init(heap_t *h) { *h = (heap_t){0}; }

void heap_free(heap_t *h) {
  for (uint32_t i = 0; i < h->page_count; i++) free(h->pages[i].list);
  free(h->blocks), free(h->pages), free(h->by_page.entries), free(h->made.entries);
}

static uint64_t page_key(int32_t process, uint64_t number) { return mix((uint32_t)process, number); }

static struct owned_page *find_page(const heap_t *h, int32_t process, uint64_t number) {
  const uint32_t *at = map_get(&h->by_page, page_key(process, number));
  return at ? &h->pages[*at - 1] : NULL;
}

static struct owned_page *add_page(heap_t *h, int32_t process, uint64_t number) {
  uint32_t *at = map_put(&h->by_page, page_key(process, number));
  if (!*at) {
    if (h->page_count == h->page_cap) {
      h->page_cap = h->page_cap ? h->page_cap * 2 : 256;
      h->pages = realloc(h->pages, h->page_cap * sizeof *h->pages);
      if (!h->pages) abort();
    }
    h->pages[h->page_count] = (struct owned_page){.process = process, .number = number, .block = NO_BLOCK};
    *at = ++h->page_count;
  }
  return &h->pages[*at - 1];
}

// The part of a page between two offsets belongs to the block from now on.
static void own_part(struct owned_page *p, uint32_t from, uint32_t to, uint32_t block) {
  if (from == 0 && to == PAGE_SIZE) {
    free(p->list);
    p->list = NULL;
    p->block = block;
    return;
  }
  if (!p->list) {
    if (p->block == block) return;
    p->list = malloc(PAGE_OWNERS * sizeof *p->list);
    if (!p->list) abort();
    for (uint32_t i = 0; i < PAGE_OWNERS; i++) p->list[i] = p->block;
  }
  for (uint32_t i = from / 8; i < (to + 7) / 8; i++) p->list[i] = block;
}

static void own(heap_t *h, int32_t process, uint64_t start, uint64_t size, uint32_t block) {
  uint64_t first = start >> 12, last = (start + size - 1) >> 12;
  if (!size || start + size < start) return;
  if (block == NO_BLOCK && last - first >= h->page_count) {  // rather look at the pages than at the addresses
    for (uint32_t i = 0; i < h->page_count; i++) {
      struct owned_page *p = &h->pages[i];
      if (p->process != process || p->number < first || p->number > last) continue;
      own_part(p, p->number == first ? start & 4095 : 0, p->number == last ? ((start + size - 1) & 4095) + 1 : PAGE_SIZE, NO_BLOCK);
    }
    return;
  }
  for (uint64_t number = first; number <= last; number++) {
    struct owned_page *p = block == NO_BLOCK ? find_page(h, process, number) : add_page(h, process, number);
    if (p) own_part(p, number == first ? start & 4095 : 0, number == last ? ((start + size - 1) & 4095) + 1 : PAGE_SIZE, block);
  }
}

uint32_t heap_at(const heap_t *h, int32_t process, uint64_t address) {
  const struct owned_page *p = find_page(h, process, address >> 12);
  uint32_t i = !p ? NO_BLOCK : p->list ? p->list[(address & 4095) >> 3] : p->block;
  return i != NO_BLOCK && address >= h->blocks[i].start && address - h->blocks[i].start < h->blocks[i].size ? i : NO_BLOCK;
}

void heap_forget(heap_t *h, int32_t process, uint64_t start, uint64_t size) { own(h, process, start, size, NO_BLOCK); }
void heap_forget_all(heap_t *h, int32_t process) { own(h, process, 0, UINT64_MAX, NO_BLOCK); }

// ---- blocks ----

// The block that begins there and has not been freed.
static uint32_t find_live(const heap_t *h, int32_t process, uint64_t start) {
  uint32_t i = heap_at(h, process, start);
  return i != NO_BLOCK && h->blocks[i].start == start && h->blocks[i].freed == NEVER ? i : NO_BLOCK;
}

static void set_free(heap_t *h, uint32_t block, const allocation_t *a, uint32_t thread, uint64_t now) {
  if (block == NO_BLOCK || h->blocks[block].freed != NEVER) return;
  h->blocks[block].freed = now;
  h->blocks[block].freer = thread;
  h->blocks[block].freed_at = a->at;
}

static uint32_t add_block(heap_t *h, block_t block) {
  if (h->count == MOST_BLOCKS) return NO_BLOCK;
  if (h->count == h->cap) {
    h->cap = h->cap ? h->cap * 2 : 1024;
    h->blocks = realloc(h->blocks, h->cap * sizeof *h->blocks);
    if (!h->blocks) abort();
  }
  h->blocks[h->count] = block;
  return h->count++;
}

void heap_call(heap_t *h, allocation_t *a, int32_t process, uint32_t thread, uint64_t now) {
  a->block = NO_BLOCK;
  if (a->kind == FREES) set_free(h, find_live(h, process, a->arg[0]), a, thread, now);
  if (a->kind == REALLOCATES || a->kind == REALLOCATES_ARRAY) a->block = find_live(h, process, a->arg[0]);
}

uint32_t heap_return(heap_t *h, machine_t *m, const allocation_t *a, uint64_t result, int32_t process, uint32_t thread, uint32_t name, uint64_t now) {
  uint64_t size = a->arg[0], identity = mix(mix(name, a->at.pc), a->at.depth);
  if (a->kind == FREES || a->kind == NO_ALLOCATOR) return NO_BLOCK;
  if (a->kind == ALLOCATES_ARRAY) size = a->arg[0] * a->arg[1];
  if (a->kind == ALLOCATES_ALIGNED || a->kind == REALLOCATES) size = a->arg[1];
  if (a->kind == REALLOCATES_ARRAY) size = a->arg[1] * a->arg[2];
  if (a->kind == ALLOCATES_TO) {
    size = a->arg[2];
    if (result || !cpu_peek(&m->cpu, m->cpu.satp, a->arg[0], &result, 8)) return NO_BLOCK;
  }
  if (result || !size) set_free(h, a->block, a, thread, now);
  if (!result || !size) return NO_BLOCK;
  for (uint8_t i = 0; i < a->at.depth; i++) identity = mix(identity, a->at.back[i]);
  identity = mix(identity, ++*map_put(&h->made, identity));
  uint32_t block = add_block(h, (block_t){.start = result, .size = size, .freed = NEVER, .identity = identity, .maker = thread, .made_at = a->at});
  own(h, process, result, size, block);  // even NO_BLOCK: the memory must not pass for the block that was there before
  return block;
}
