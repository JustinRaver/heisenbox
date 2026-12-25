#include "shared.h"

#include <stdlib.h>
#include <string.h>

enum { TOUCHED_BY = 0xffff, SHARED = 1 << 16, WRITTEN = 1 << 17 };
#define MOST_LIVES (NOBODY / PAGE_GRANULES - 1)

static void *grow(void *list, uint32_t count, uint32_t *cap, size_t size) {
  if (count < *cap) return list;
  *cap = *cap ? *cap * 2 : 256;
  list = realloc(list, *cap * size);
  if (!list) abort();
  return list;
}

void shared_init(shared_t *s, const machine_t *m) {
  *s = (shared_t){.pages = (uint32_t)(m->cpu.ram_size >> 12), .thread = NOBODY};
  s->life_of = malloc(s->pages * sizeof *s->life_of);
  if (!s->life_of) abort();
}

void shared_free(shared_t *s) { free(s->life_of), free(s->lives), free(s->marks), free(s->unused); }

void shared_begin(shared_t *s, bool second) {
  if (second && !s->second) s->known = s->life_count;
  s->second = second;
  s->life_count = 0;
  s->page = s->task = 0;
  memset(s->life_of, 0, s->pages * sizeof *s->life_of);
}

uint32_t shared_thread(shared_t *s, machine_t *m) {
  uint64_t task = m->cpu.prv == PRV_U ? m->cpu.sscratch : m->cpu.x[4];
  if (task != s->task) {
    const thread_t *t = schedule_find(&m->schedule, task);
    s->task = task;
    s->thread = t && !t->system ? (uint32_t)(t - m->schedule.threads) : NOBODY;
  }
  return m->schedule.started ? s->thread : NOBODY;
}

static uint32_t take_marks(shared_t *s) {
  uint32_t piece;
  if (s->unused_count) {
    piece = s->unused[--s->unused_count];
  } else {
    s->marks = grow(s->marks, s->marks_count, &s->marks_cap, sizeof *s->marks);
    piece = s->marks_count++;
  }
  memset(s->marks[piece], 0, sizeof *s->marks);
  return piece;
}

static uint32_t life_of_page(shared_t *s, uint32_t page, uint64_t space) {
  uint32_t number = s->life_of[page];
  if (number) {
    if (s->lives[number].space != space) s->lives[number].space = 0;
    return number;
  }
  if (s->life_count == MOST_LIVES || (s->second && s->life_count == s->known)) return 0;
  number = s->life_of[page] = ++s->life_count;
  if (!s->second) {
    s->lives = grow(s->lives, number, &s->life_cap, sizeof *s->lives);
    s->lives[number].marks = take_marks(s);
  }
  s->lives[number].space = space;
  return number;
}

uint32_t shared_granule(shared_t *s, machine_t *m, uint64_t va) {
  if ((va & PAGE_MASK) != s->page || m->cpu.satp != s->space) {
    uint64_t pa;
    if (!cpu_translate_quiet(&m->cpu, m->cpu.satp, va & PAGE_MASK, &pa) || !pa_in_ram(&m->cpu, pa, PAGE_SIZE)) return NOBODY;
    uint32_t life = life_of_page(s, (uint32_t)((pa - RAM_BASE) >> 12), m->cpu.satp);
    if (!life) return NOBODY;
    s->page = va & PAGE_MASK;
    s->space = m->cpu.satp;
    s->first = life * PAGE_GRANULES;
  }
  return s->first + (uint32_t)((va & (PAGE_SIZE - 1)) >> 3);
}

static bool conflicts(uint32_t mark) { return (mark & (SHARED | WRITTEN)) == (SHARED | WRITTEN); }

static void end_life(shared_t *s, uint32_t page) {
  uint32_t number = s->life_of[page];
  s->life_of[page] = 0;
  if (!number || s->second) return;
  struct life *life = &s->lives[number];
  for (uint32_t i = 0; i < PAGE_GRANULES; i++)
    if (conflicts(s->marks[life->marks][i])) return;
  s->unused = grow(s->unused, s->unused_count, &s->unused_cap, sizeof *s->unused);
  s->unused[s->unused_count++] = life->marks;
  life->marks = NOBODY;
}

// The process that writes to a page goes on with the copy as if it were the page. If it was the only
// one that has used it so far, the life goes on there, and whoever has the old page begins a new one.
static void follow_copy(shared_t *s, const machine_t *m, uint32_t from, uint32_t to) {
  uint32_t number = s->life_of[from];
  if (!number || s->lives[number].space != m->cpu.satp) return;
  s->life_of[to] = number;
  s->life_of[from] = 0;
}

void shared_event(shared_t *s, const machine_t *m, const uint64_t *arg) {
  if (arg[0] == EVENT_FORK || arg[0] == EVENT_EXIT) s->task = 0;  // another thread may get the same address
  if ((arg[0] != EVENT_FREE && arg[0] != EVENT_COPY) || !pa_in_ram(&m->cpu, arg[2], PAGE_SIZE)) return;
  uint32_t page = (uint32_t)((arg[2] - RAM_BASE) >> 12);
  s->page = 0;
  if (arg[0] == EVENT_COPY) {
    if (pa_in_ram(&m->cpu, arg[3], PAGE_SIZE)) follow_copy(s, m, page, (uint32_t)((arg[3] - RAM_BASE) >> 12));
    return;
  }
  for (uint64_t i = 0; i < arg[3] >> 12 && page + i < s->pages; i++) end_life(s, page + (uint32_t)i);
}

void shared_mark(shared_t *s, uint32_t granule, uint32_t thread, bool writes) {
  uint32_t *mark = &s->marks[s->lives[granule / PAGE_GRANULES].marks][granule % PAGE_GRANULES], self = (thread + 1) & TOUCHED_BY;
  if (!(*mark & TOUCHED_BY)) *mark |= self;
  else if ((*mark & TOUCHED_BY) != self) *mark |= SHARED;
  if (writes) *mark |= WRITTEN;
}

bool shared_with_others(const shared_t *s, const machine_t *m, uint32_t granule, uint32_t thread) {
  uint32_t mark = s->marks[s->lives[granule / PAGE_GRANULES].marks][granule % PAGE_GRANULES], first = mark & TOUCHED_BY;
  if (mark & SHARED) return true;
  return first && first != ((thread + 1) & TOUCHED_BY) && !m->schedule.threads[first - 1].ended;
}

bool shared_conflicts(const shared_t *s, uint32_t granule) {
  uint32_t piece = s->lives[granule / PAGE_GRANULES].marks;
  return piece != NOBODY && conflicts(s->marks[piece][granule % PAGE_GRANULES]);
}

void shared_range(shared_t *s, machine_t *m, uint64_t from, uint64_t to, void (*visit)(void *context, uint32_t granule), void *context) {
  uint64_t end = (to + PAGE_SIZE - 1) & PAGE_MASK, pa;
  for (uint64_t va = from & PAGE_MASK; (va = cpu_find_mapped(&m->cpu, m->cpu.satp, va, end, &pa)) < end; va += PAGE_SIZE) {
    uint32_t life = pa_in_ram(&m->cpu, pa, PAGE_SIZE) ? s->life_of[(pa - RAM_BASE) >> 12] : 0;
    if (!life || s->lives[life].marks == NOBODY) continue;
    for (uint32_t i = 0; i < PAGE_GRANULES; i++)
      if (s->marks[s->lives[life].marks][i]) visit(context, life * PAGE_GRANULES + i);
  }
}
