// A hash table from 64-bit keys to 32-bit values, and the mixing function behind it.
#ifndef HEISENBOX_MAP_H
#define HEISENBOX_MAP_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  struct map_entry {
    uint64_t key;  // 0 where nothing is stored
    uint32_t value;
  } *entries;
  uint32_t used, cap;
} map_t;

// The first multiplication keeps mix(1, 2) and mix(2, 1) apart, also for small numbers.
static inline uint64_t mix(uint64_t h, uint64_t v) {
  h = (h * 0x9e3779b97f4a7c15ull ^ v) * 0xff51afd7ed558ccdull;
  h = (h ^ h >> 33) * 0xc4ceb9fe1a85ec53ull;
  return h ^ h >> 33;
}

static inline struct map_entry *map_slot(const map_t *m, uint64_t key) {
  uint32_t i = (uint32_t)mix(0x9e3779b97f4a7c15ull, key) & (m->cap - 1);
  while (m->entries[i].key && m->entries[i].key != key) i = (i + 1) & (m->cap - 1);
  return &m->entries[i];
}

// Returns null if the key is not there.
static inline uint32_t *map_get(const map_t *m, uint64_t key) {
  if (!m->cap) return NULL;
  struct map_entry *e = map_slot(m, key ? key : UINT64_MAX);
  return e->key ? &e->value : NULL;
}

// Returns the value of the key, which is 0 if the key is new.
static inline uint32_t *map_put(map_t *m, uint64_t key) {
  if (m->used * 2 >= m->cap) {
    map_t bigger = {.cap = m->cap ? m->cap * 2 : 64, .used = m->used};
    bigger.entries = calloc(bigger.cap, sizeof *bigger.entries);
    if (!bigger.entries) abort();
    for (uint32_t i = 0; i < m->cap; i++)
      if (m->entries[i].key) *map_slot(&bigger, m->entries[i].key) = m->entries[i];
    free(m->entries);
    *m = bigger;
  }
  struct map_entry *e = map_slot(m, key ? key : UINT64_MAX);
  if (!e->key) {
    e->key = key ? key : UINT64_MAX;
    m->used++;
  }
  return &e->value;
}

static inline void map_clear(map_t *m) {
  if (m->used) memset(m->entries, 0, m->cap * sizeof *m->entries);
  m->used = 0;
}

#endif
