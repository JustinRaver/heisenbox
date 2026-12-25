#include "shared.h"

#include <stdlib.h>
#include <sys/mman.h>

enum { TOUCHED_BY = 0xffff, SHARED = 1 << 16, WRITTEN = 1 << 17 };

void shared_init(shared_t *s, const machine_t *m) {
  *s = (shared_t){.size = m->cpu.ram_size / 8 * sizeof(uint32_t), .thread = NOBODY};
  s->marks = mmap(NULL, s->size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (s->marks == MAP_FAILED) abort();
}

void shared_free(shared_t *s) { munmap(s->marks, s->size); }

void shared_forget(shared_t *s) { s->page = s->task = 0; }

uint32_t shared_thread(shared_t *s, machine_t *m) {
  if (m->cpu.sscratch != s->task) {
    const thread_t *t = schedule_find(&m->schedule, m->cpu.sscratch);
    s->task = m->cpu.sscratch;
    s->page = 0;
    s->thread = t && !t->system ? (uint32_t)(t - m->schedule.threads) : NOBODY;
  }
  return m->schedule.started ? s->thread : NOBODY;
}

uint32_t shared_granule(shared_t *s, machine_t *m, uint64_t va) {
  if ((va & PAGE_MASK) != s->page || !s->page) {
    uint64_t pa;
    if (!cpu_translate_quiet(&m->cpu, m->cpu.satp, va & PAGE_MASK, &pa) || !pa_in_ram(&m->cpu, pa, PAGE_SIZE)) return NOBODY;
    s->page = va & PAGE_MASK;
    s->base = pa - RAM_BASE;
  }
  return (uint32_t)((s->base + (va & (PAGE_SIZE - 1))) >> 3);
}

void shared_mark(shared_t *s, uint32_t granule, uint32_t thread, bool writes) {
  uint32_t *mark = &s->marks[granule], self = (thread + 1) & TOUCHED_BY;
  if (!(*mark & TOUCHED_BY)) *mark |= self;
  else if ((*mark & TOUCHED_BY) != self) *mark |= SHARED;
  if (writes) *mark |= WRITTEN;
}

bool shared_conflicts(const shared_t *s, uint32_t granule) {
  return (s->marks[granule] & (SHARED | WRITTEN)) == (SHARED | WRITTEN);
}
