// mmap and munmap for WebAssembly, under other names (see the Makefile). Those of wasi-libc
// write zeros at once. heisenbox asks for large pieces and uses little of them, and new memory
// is zero already: a browser provides it when it is used.
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>

#define WASM_PAGE 65536u
#define MOST_PIECES 256

static struct piece {
  uint8_t *at;
  size_t size;
  bool used;
} pieces[MOST_PIECES];

void *mmap(void *where, size_t size, int protection, int flags, int file, off_t offset) {
  (void)where, (void)protection, (void)flags, (void)file, (void)offset;
  struct piece *best = NULL, *empty = NULL;
  for (struct piece *p = pieces; p < pieces + MOST_PIECES; p++) {
    if (!p->at && !empty) empty = p;
    if (p->at && !p->used && p->size >= size && (!best || p->size < best->size)) best = p;
  }
  if (best) {
    best->used = true;
    return memset(best->at, 0, size);
  }
  size_t pages = (size + WASM_PAGE - 1) / WASM_PAGE, before = __builtin_wasm_memory_grow(0, pages);
  if (before == SIZE_MAX) return MAP_FAILED;
  uint8_t *at = (uint8_t *)(before * WASM_PAGE);
  if (empty) *empty = (struct piece){at, pages * WASM_PAGE, true};
  return at;
}

int munmap(void *at, size_t size) {
  (void)size;
  for (struct piece *p = pieces; p < pieces + MOST_PIECES; p++)
    if (p->at == at) p->used = false;
  return 0;
}
