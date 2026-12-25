// What the readers of an untrusted file share: reading with bounds checks, growing lists and finding the
// address range that holds an address.
#ifndef HEISENBOX_BYTES_H
#define HEISENBOX_BYTES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  const uint8_t *data;
  size_t size;
} bytes_t;

static inline bool within(uint64_t offset, uint64_t length, uint64_t size) {
  return offset <= size && length <= size - offset;
}

typedef struct {
  const uint8_t *at, *end;
  bool bad;  // something did not fit; everything read since then is 0
} cursor_t;

static inline cursor_t cursor(bytes_t b) { return (cursor_t){.at = b.data, .end = b.data ? b.data + b.size : NULL}; }

static inline size_t left(const cursor_t *c) { return (size_t)(c->end - c->at); }

static inline bytes_t take(cursor_t *c, uint64_t length) {
  if (c->bad || length > left(c)) {
    c->bad = true;
    c->at = c->end;
    return (bytes_t){0};
  }
  bytes_t b = {c->at, (size_t)length};
  c->at += length;
  return b;
}

static inline uint64_t fixed(cursor_t *c, unsigned width) {
  bytes_t b = take(c, width);
  uint64_t value = 0;
  for (size_t i = b.size; i-- > 0;) value = value << 8 | b.data[i];
  return value;
}

static inline uint8_t u8(cursor_t *c) { return (uint8_t)fixed(c, 1); }
static inline uint16_t u16(cursor_t *c) { return (uint16_t)fixed(c, 2); }
static inline uint32_t u32(cursor_t *c) { return (uint32_t)fixed(c, 4); }
static inline uint64_t u64(cursor_t *c) { return fixed(c, 8); }

static inline uint64_t leb(cursor_t *c, bool with_sign) {
  uint64_t value = 0;
  unsigned shift = 0;
  uint8_t byte;
  do {
    byte = u8(c);
    if (shift < 64) value |= (uint64_t)(byte & 0x7f) << shift, shift += 7;
  } while (byte & 0x80);
  if (with_sign && shift < 64 && byte & 0x40) value |= ~(uint64_t)0 << shift;
  return value;
}

static inline uint64_t uleb(cursor_t *c) { return leb(c, false); }

static inline const char *text(cursor_t *c) {
  const uint8_t *nul = c->bad || !left(c) ? NULL : memchr(c->at, 0, left(c));
  if (!nul) {
    c->bad = true;
    c->at = c->end;
    return "";
  }
  return (const char *)take(c, (uint64_t)(nul - c->at) + 1).data;
}

// Cuts a table of strings after its last terminator, so that every offset below the size starts a whole string.
static inline bytes_t string_table(bytes_t b) {
  while (b.size && b.data[b.size - 1]) b.size--;
  return b;
}

static inline const char *string_at(bytes_t table, uint64_t offset) {
  return offset < table.size ? (const char *)table.data + offset : NULL;
}

// Makes room for one more element. False, and `out_of_memory` set, if there is none.
static inline bool grow(bool *out_of_memory, void *list, size_t count, size_t *cap, size_t each) {
  if (count < *cap) return true;
  size_t bigger = *cap ? *cap * 2 : 64;
  void *old;
  memcpy(&old, list, sizeof old);
  void *grown = bigger <= SIZE_MAX / each ? realloc(old, bigger * each) : NULL;
  if (!grown) {
    *out_of_memory = true;
    return false;
  }
  memcpy(list, &grown, sizeof grown);
  *cap = bigger;
  return true;
}

// Needs a structure `owner` with a flag `out_of_memory`, and an array of `list`, `count` and `cap`.
#define PUSH(owner, array, ...)                                                                                \
  (grow(&(owner)->out_of_memory, &(array).list, (array).count, &(array).cap, sizeof *(array).list)             \
       ? ((array).list[(array).count++] = (__VA_ARGS__), true)                                                 \
       : false)

typedef struct {
  const char *raw;
  char *pretty;  // made at the first lookup; the same as `raw` if there is nothing to demangle
} name_t;

static inline void free_name(name_t *name) {
  if (name->pretty != name->raw) free(name->pretty);
}

static inline uint64_t after(uint64_t start, uint64_t length) {
  return length > UINT64_MAX - start ? UINT64_MAX : start + length;
}

// An address range. `cover` is the span up to this one, in order of start, that reaches furthest.
typedef struct {
  uint64_t start, end;
  size_t cover, item;
} span_t;

typedef struct {
  span_t *list;
  size_t count, cap;
} spans_t;

// The span that starts last among those not above the address, or, if that one has ended, one that still reaches it.
static inline const span_t *spans_find(const spans_t *spans, uint64_t address) {
  size_t low = 0, high = spans->count;
  while (low < high) {
    size_t middle = low + (high - low) / 2;
    if (spans->list[middle].start <= address) low = middle + 1;
    else high = middle;
  }
  if (!low) return NULL;
  const span_t *last = &spans->list[low - 1];
  if (address < last->end) return last;
  const span_t *cover = &spans->list[last->cover];
  return address < cover->end ? cover : NULL;
}

#endif
