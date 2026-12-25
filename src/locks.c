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

bool locks_overlap(const locks_t *l, uint32_t a, uint32_t b) {
  const struct lock_set *x = &l->sets[a], *y = &l->sets[b];
  for (uint32_t i = 0; i < x->count; i++)
    for (uint32_t k = 0; k < y->count; k++)
      if (x->word[i] == y->word[k] && is_lock(&l->words[x->word[i]])) return true;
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

static void take(locks_t *l, uint32_t index, uint32_t thread) {
  struct lock_word *w = &l->words[index];
  struct holder *h = &l->holder[thread];
  w->holder = thread;
  w->taken_in = h->section;
  if (w->taker == NOBODY) w->taker = thread;
  w->several |= w->taker != thread;
  if (!is_lock(w) || h->count == MOST_HELD) return;
  h->held[h->count++] = index;
  h->atomic += !w->flag;
  find_set(l, h);
}

static void give_back(locks_t *l, uint32_t index) {
  struct lock_word *w = &l->words[index];
  struct holder *h = &l->holder[w->holder];
  w->holder = NOBODY;
  for (uint32_t i = 0; i < h->count; i++) {
    if (h->held[i] != index) continue;
    h->held[i] = h->held[--h->count];
    h->atomic -= !w->flag;
    h->section += !w->flag;
    find_set(l, h);
    return;
  }
}

void locks_begin(locks_t *l) {
  memset(l->holder, 0, sizeof l->holder);
  for (uint32_t i = 0; i < l->word_count; i++) l->words[i].holder = NOBODY;
  for (uint32_t i = 0; i < l->word_count; i++)
    if (l->words[i].first_holder != NOBODY && is_lock(&l->words[i])) take(l, i, l->words[i].first_holder);
}

// Whether a thread that changes the word like this can mean to take or to give back a lock.
static bool proper(const locks_t *l, const struct lock_word *w, uint32_t thread, const access_t *a) {
  return w->flag ? l->holder[thread].atomic : a->kind == ACCESS_ATOMIC;
}

void locks_change(locks_t *l, uint32_t thread, uint64_t place, const access_t *a) {
  if (a->value == a->old) return;
  uint32_t *known = map_get(&l->word_index, place);
  if (!known) {
    struct lock_word new = {.place = place, .free_value = a->old, .holder = NOBODY, .first_holder = NOBODY, .taker = NOBODY, .flag = a->kind != ACCESS_ATOMIC};
    if (!proper(l, &new, thread, a) || (new.flag && a->old && a->value)) return;
    if (new.flag && !a->value) new.free_value = 0, new.guessed_again = true, new.first_holder = new.taker = thread;
    l->words = grow(l->words, l->word_count, &l->word_cap, sizeof *l->words);
    l->words[l->word_count++] = new;
    known = map_put(&l->word_index, place);
    *known = l->word_count;
  }
  uint32_t index = *known - 1, holder = l->words[index].holder;
  struct lock_word *w = &l->words[index];
  bool back = a->value == w->free_value;
  if (w->no_lock) return;
  if (holder == NOBODY) {
    if (a->old == w->free_value && proper(l, w, thread, a)) take(l, index, thread);
    return;
  }
  if (holder == thread) {
    if (!back) return;
    if (w->flag && !proper(l, w, thread, a)) w->no_lock = true;
    if (w->flag && l->holder[thread].section != w->taken_in) w->outlived = true;
    give_back(l, index);
    return;
  }
  if (!back && !w->flag) return;  // it waits for the lock and says so
  give_back(l, index);
  if (w->guessed_again || w->flag) {
    w->no_lock = true;
    return;
  }
  w->guessed_again = true;
  w->free_value = a->old;
  w->first_holder = holder;
  if (proper(l, w, thread, a)) take(l, index, thread);
}
