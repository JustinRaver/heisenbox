#include "coverage.h"

#include "schedule.h"

#define TOUCHES (1u << 16)

void coverage_init(coverage_t *v, const map_t *known) {
  *v = (coverage_t){.known = known, .counts = calloc(COVER_SIZE, 1), .touches = calloc(TOUCHES, sizeof(touch_t))};
  if (!v->counts || !v->touches) abort();
}

void coverage_begin(coverage_t *v) {
  memset(v->counts, 0, COVER_SIZE);
  v->run++;
  v->last = NOBODY;
  v->code_count = 0;
  v->too_much_code = false;
}

static void count(coverage_t *v, uint32_t first, uint32_t second, enum meeting how, bool held) {
  uint8_t *n = &v->counts[coverage_index(first, second, how, held)];
  if (*n < 255) ++*n;
}

void coverage_touch(coverage_t *v, uint64_t place, uint32_t thread, uint32_t point, bool writes) {
  touch_t *t = &v->touches[mix(1, place) & (TOUCHES - 1)];
  bool held = v->last != thread;
  v->last = thread;
  if (t->run != v->run || t->place != place) *t = (touch_t){.place = place, .run = v->run, .writer = NOBODY, .reader = NOBODY};
  if (!writes) {
    if (t->reader == thread) return;  // it sees the same value once more
    if (t->writer != NOBODY && t->writer != thread) count(v, t->written_at, point, READ_WRITTEN, held);
    t->reader = thread;
    t->read_at = point;
    return;
  }
  if (t->writer != NOBODY && t->writer != thread) count(v, t->written_at, point, WROTE_OVER_WRITTEN, held);
  if (t->reader != NOBODY && t->reader != thread) count(v, t->read_at, point, WROTE_OVER_READ, held);
  t->writer = thread;
  t->written_at = point;
  t->reader = NOBODY;
}

void coverage_code(coverage_t *v, code_page_t *page, uint32_t slot) {
  uint64_t key = code_key(page, slot);
  if (map_get(v->known, key)) return;
  if (v->code_count == MOST_NEW_CODE) {
    v->too_much_code = true;
    return;
  }
  v->code[v->code_count].key = key;
  v->code[v->code_count].page = page;
  v->code[v->code_count].pfn = page->pfn;
  v->code[v->code_count++].slot = slot;
}

void coverage_end(coverage_t *v, cpu_t *c) {
  if (v->too_much_code) {
    cpu_flush_code(c);
    return;
  }
  for (uint32_t i = 0; i < v->code_count; i++) {
    code_page_t *page = c->code[v->code[i].pfn];
    if (page && page == v->code[i].page) page->ops[v->code[i].slot].fn = page->decode;
  }
}
