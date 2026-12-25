#include "locks.h"

static void *grow(void *list, uint32_t count, uint32_t *cap, size_t size) {
  if (count < *cap) return list;
  *cap = *cap ? *cap * 2 : 64;
  list = realloc(list, *cap * size);
  if (!list) abort();
  return list;
}

void locks_init(locks_t *l) {
  *l = (locks_t){.set_count = 1};
  l->sets = grow(NULL, 0, &l->set_cap, sizeof *l->sets);
  l->sets[0] = (struct lock_set){0};
}

void locks_free(locks_t *l) { free(l->words), free(l->word_index.entries), free(l->sets), free(l->set_index.entries); }

void locks_begin(locks_t *l) {
  memset(l->holder, 0, sizeof l->holder);
  for (uint32_t i = 0; i < l->word_count; i++) l->words[i].holder = NOBODY;
}

bool locks_overlap(const locks_t *l, uint32_t a, uint32_t b) {
  const struct lock_set *x = &l->sets[a], *y = &l->sets[b];
  for (uint32_t i = 0; i < x->count; i++)
    for (uint32_t k = 0; k < y->count; k++)
      if (x->word[i] == y->word[k]) return true;
  return false;
}

static void find_set(locks_t *l, struct holder *h) {
  struct lock_set set = {0};
  uint64_t key = 0;
  for (uint32_t i = 0; i < h->count; i++) {
    if (l->words[h->held[i]].no_lock) continue;
    set.word[set.count++] = h->held[i];
    key += mix(1, h->held[i]);  // the order does not matter
  }
  h->set = 0;
  if (!set.count) return;
  uint32_t *known = map_put(&l->set_index, key);
  if (!*known) {
    l->sets = grow(l->sets, l->set_count, &l->set_cap, sizeof *l->sets);
    l->sets[l->set_count] = set;
    *known = l->set_count++;
  }
  h->set = *known;
}

static void take(locks_t *l, uint32_t word, uint32_t thread) {
  struct holder *h = &l->holder[thread];
  if (h->count == MOST_HELD) return;
  h->held[h->count++] = word;
  l->words[word].holder = thread;
  find_set(l, h);
}

static void set_free(locks_t *l, uint32_t word) {
  struct holder *h = &l->holder[l->words[word].holder];
  for (uint32_t i = 0; i < h->count; i++)
    if (h->held[i] == word) h->held[i--] = h->held[--h->count];
  l->words[word].holder = NOBODY;
  find_set(l, h);
}

void locks_change(locks_t *l, uint32_t thread, uint64_t place, const access_t *a) {
  uint32_t *known = map_get(&l->word_index, place);
  if (!known) {
    if (a->kind != ACCESS_ATOMIC || a->value == a->old) return;
    l->words = grow(l->words, l->word_count, &l->word_cap, sizeof *l->words);
    l->words[l->word_count++] = (struct lock_word){.place = place, .free_value = a->old, .holder = NOBODY};
    *map_put(&l->word_index, place) = l->word_count;
    take(l, l->word_count - 1, thread);
    return;
  }
  uint32_t index = *known - 1;
  struct lock_word *w = &l->words[index];
  if (w->holder == NOBODY) {
    if (a->kind == ACCESS_ATOMIC && a->old == w->free_value && a->value != a->old) take(l, index, thread);
  } else if (a->value == w->free_value) {
    if (w->holder != thread) w->no_lock = true;
    set_free(l, index);
  }
}
