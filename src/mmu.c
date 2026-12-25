// Address translation (Sv39) and the bookkeeping that keeps decoded code true to memory.
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "cpu.h"
#include "machine.h"
#include "mmu.h"

enum { PTE_V = 1, PTE_R = 2, PTE_W = 4, PTE_X = 8, PTE_U = 16, PTE_A = 64, PTE_D = 128 };

static uint64_t *pte_at(const cpu_t *c, uint64_t pa) {
  return pa_in_ram(c, pa, 8) ? (uint64_t *)(c->ram + (pa - RAM_BASE)) : NULL;
}

// Walks the page table and returns the entry of the page, null if there is none. `span` tells how
// much memory the last entry on the way stands for.
static uint64_t *walk(const cpu_t *c, uint64_t satp, uint64_t va, uint64_t *pa, uint64_t *span) {
  *span = PAGE_SIZE << 18;
  if ((int64_t)(va << 25) >> 25 != (int64_t)va) return NULL;
  uint64_t table = (satp & 0xfffffffffffull) << 12;
  for (int level = 2; level >= 0; level--) {
    *span = PAGE_SIZE << (9 * level);
    uint64_t *pte = pte_at(c, table + ((va >> (12 + 9 * level)) & 511) * 8);
    if (!pte) return NULL;
    uint64_t e = *pte;
    if (!(e & PTE_V) || (!(e & PTE_R) && (e & PTE_W)) || e >> 54) return NULL;
    uint64_t base = ((e >> 10) & 0xfffffffffffull) << 12;
    if (!(e & (PTE_R | PTE_X))) {
      table = base;
      continue;
    }
    if (base & (*span - 1)) return NULL;
    *pa = base | (va & (*span - 1));
    return pte;
  }
  return NULL;
}

static bool allowed(const cpu_t *c, uint64_t pte, enum access acc) {
  if (c->prv == PRV_U) {
    if (!(pte & PTE_U)) return false;
  } else if (pte & PTE_U) {
    if (acc == ACC_EXEC || !c->sum) return false;
  }
  switch (acc) {
    case ACC_READ: return (pte & PTE_R) || (c->mxr && (pte & PTE_X));
    case ACC_WRITE: return pte & PTE_W;
    default: return pte & PTE_X;
  }
}

static bool fault(cpu_t *c, enum access acc, bool page, uint64_t va) {
  static const uint8_t causes[3][2] = {
      [ACC_READ] = {CAUSE_LOAD_ACCESS, CAUSE_LOAD_PAGE},
      [ACC_WRITE] = {CAUSE_STORE_ACCESS, CAUSE_STORE_PAGE},
      [ACC_EXEC] = {CAUSE_FETCH_ACCESS, CAUSE_FETCH_PAGE},
  };
  c->trap_cause = causes[acc][page];
  c->trap_value = va;
  return false;
}

bool mmu_translate(cpu_t *c, uint64_t va, enum access acc, uint64_t *pa) {
  if (!(c->satp >> 60)) {
    *pa = va;
    return true;
  }
  uint64_t span, *pte = walk(c, c->satp, va, pa, &span);
  if (!pte || !allowed(c, *pte, acc)) return fault(c, acc, true, va);
  uint64_t want = acc == ACC_WRITE ? PTE_A | PTE_D : PTE_A;
  if ((*pte & want) != want) {
    cpu_mark_dirty(c, (uint64_t)((uint8_t *)pte - c->ram) >> 12);
    *pte |= want;
  }
  return true;
}

bool cpu_translate_quiet(cpu_t *c, uint64_t satp, uint64_t va, uint64_t *pa) {
  if (!(satp >> 60)) {
    *pa = va;
    return true;
  }
  uint64_t span;
  return walk(c, satp, va, pa, &span) != NULL;
}

uint64_t cpu_find_mapped(cpu_t *c, uint64_t satp, uint64_t va, uint64_t end, uint64_t *pa) {
  for (uint64_t span; va < end; va = (va | (span - 1)) + 1)
    if (walk(c, satp, va, pa, &span)) return va;
  return end;
}

bool cpu_peek(cpu_t *c, uint64_t satp, uint64_t va, void *out, size_t len) {
  uint8_t *to = out;
  while (len) {
    uint64_t pa, part = PAGE_SIZE - (va & (PAGE_SIZE - 1));
    if (part > len) part = len;
    if (!cpu_translate_quiet(c, satp, va, &pa) || !pa_in_ram(c, pa, part)) return false;
    memcpy(to, c->ram + (pa - RAM_BASE), part);
    to += part, va += part, len -= part;
  }
  return true;
}

bool cpu_read_physical(const cpu_t *c, uint64_t pa, void *out, size_t len) {
  if (!pa_in_ram(c, pa, len)) return false;
  memcpy(out, c->ram + (pa - RAM_BASE), len);
  return true;
}

// ---- decoded code ----

static void drop_code_page(cpu_t *c, uint64_t pfn) {
  code_page_t *page = c->code[pfn];
  c->code[pfn] = NULL;
  for (int s = 0; s < 2; s++)
    for (int i = 0; i < TLB_SIZE; i++)
      if (c->exec_tlbs[s][i].page == page) c->exec_tlbs[s][i] = (exec_entry_t){TLB_EMPTY, NULL};
  if (c->page == page) c->reenter = true;
  free(page->behind);
  page->behind = NULL;
  page->next_free = c->free_pages;
  c->free_pages = page;
  c->code_pages--;
}

void cpu_ram_changed(cpu_t *c, uint64_t pa, uint64_t len) {
  if (!len) return;
  uint64_t first = (pa - RAM_BASE) >> 12, last = (pa + len - 1 - RAM_BASE) >> 12;
  for (uint64_t pfn = first; pfn <= last; pfn++) {
    cpu_mark_dirty(c, pfn);
    if (c->code[pfn]) drop_code_page(c, pfn);
  }
}

void cpu_flush_code(cpu_t *c) {
  for (uint64_t pfn = 0; pfn < c->ram_size >> 12; pfn++)
    if (c->code[pfn]) drop_code_page(c, pfn);
}

static uint64_t page_identity(const uint8_t *data) {
  uint64_t h = 0x9e3779b97f4a7c15ull;
  for (int i = 0; i < 4096; i += 8) {
    uint64_t w;
    memcpy(&w, data + i, 8);
    h = (h ^ w) * 0xff51afd7ed558ccdull;
    h ^= h >> 32;
  }
  return h;
}

code_page_t *mmu_code_page(cpu_t *c, uint64_t pa, handler_t *decode, handler_t *page_end) {
  uint64_t pfn = (pa - RAM_BASE) >> 12;
  if (c->code[pfn]) return c->code[pfn];
  code_page_t *page = c->free_pages;
  if (page) {
    c->free_pages = page->next_free;
  } else {
    page = malloc(sizeof *page);
    if (!page) abort();
  }
  for (int i = 0; i < SLOTS; i++) page->ops[i] = (op_t){.fn = decode};
  page->ops[SLOTS] = page->ops[SLOTS + 1] = (op_t){.fn = page_end};
  page->data = c->ram + (pfn << 12);
  page->pfn = (uint32_t)pfn;
  page->cross_insn = 0;
  page->cross_fn = NULL;
  page->behind = NULL;
  page->decode = decode;
  page->identity = page_identity(page->data);
  c->code[pfn] = page;
  c->code_pages++;
  // From now on a write to this page has to be noticed: forget every shortcut for writing.
  for (int s = 0; s < 3; s++)
    for (int i = 0; i < TLB_SIZE; i++) c->data_tlbs[s].write[i].tag = TLB_EMPTY;
  return page;
}

// ---- going back ----

void mmu_begin_undo(cpu_t *c) {
  if (!c->undo) {
    c->undo = mmap(NULL, c->ram_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (c->undo == MAP_FAILED) abort();
  }
  for (uint32_t i = 0; i < c->dirty_count; i++) c->dirty[c->dirty_list[i]] = false;
  c->dirty_count = 0;
  cpu_flush_tlb(c);  // the first write to each page has to take the slow path again
}

void mmu_undo(cpu_t *c) {
  for (uint32_t i = 0; i < c->dirty_count; i++) {
    uint32_t pfn = c->dirty_list[i];
    memcpy(c->ram + ((uint64_t)pfn << 12), c->undo + ((uint64_t)i << 12), PAGE_SIZE);
    if (c->code[pfn]) drop_code_page(c, pfn);
    c->dirty[pfn] = false;
  }
  c->dirty_count = 0;
  cpu_flush_tlb(c);
}

// ---- translation tables ----

void cpu_flush_tlb(cpu_t *c) {
  for (int s = 0; s < 3; s++)
    for (int i = 0; i < TLB_SIZE; i++)
      c->data_tlbs[s].read[i].tag = c->data_tlbs[s].write[i].tag = TLB_EMPTY;
  for (int s = 0; s < 2; s++)
    for (int i = 0; i < TLB_SIZE; i++) c->exec_tlbs[s][i] = (exec_entry_t){TLB_EMPTY, NULL};
}

void cpu_update_context(cpu_t *c) {
  c->data = &c->data_tlbs[c->prv == PRV_U ? 0 : c->sum ? 2 : 1];
  c->exec = c->exec_tlbs[c->prv];
}

static void remember(cpu_t *c, uint64_t va, uint64_t pa, enum access acc) {
  if (!pa_in_ram(c, pa, 1)) return;
  if (acc == ACC_WRITE && c->code[(pa - RAM_BASE) >> 12]) return;
  if (acc == ACC_WRITE) cpu_mark_dirty(c, (pa - RAM_BASE) >> 12);
  tlb_entry_t *table = acc == ACC_WRITE ? c->data->write : c->data->read;
  uint64_t host = (uint64_t)(uintptr_t)(c->ram + (pa - RAM_BASE));
  table[TLB_INDEX(va)] = (tlb_entry_t){va & PAGE_MASK, host - va};
}

static bool physical_read(cpu_t *c, uint64_t va, uint64_t pa, unsigned size, void *out) {
  return cpu_read_physical(c, pa, out, size) || fault(c, ACC_READ, false, va);
}

static bool physical_write(cpu_t *c, uint64_t va, uint64_t pa, unsigned size, const void *in) {
  if (!pa_in_ram(c, pa, size)) return fault(c, ACC_WRITE, false, va);
  cpu_ram_changed(c, pa, size);
  memcpy(c->ram + (pa - RAM_BASE), in, size);
  return true;
}

static unsigned first_part(uint64_t va, unsigned size) {
  uint64_t left = PAGE_SIZE - (va & (PAGE_SIZE - 1));
  return left < size ? (unsigned)left : size;
}

bool mmu_read(cpu_t *c, uint64_t va, unsigned size, uint64_t *out) {
  uint64_t pa, value = 0;
  unsigned part = first_part(va, size);
  if (!mmu_translate(c, va, ACC_READ, &pa)) return false;
  if (!physical_read(c, va, pa, part, &value)) return false;
  if (part < size) {
    if (!mmu_translate(c, va + part, ACC_READ, &pa)) return false;
    if (!physical_read(c, va + part, pa, size - part, (uint8_t *)&value + part)) return false;
  } else {
    remember(c, va, pa, ACC_READ);
  }
  *out = value;
  return true;
}

bool mmu_write(cpu_t *c, uint64_t va, unsigned size, uint64_t value) {
  uint64_t pa, pa2 = 0;
  unsigned part = first_part(va, size);
  if (!mmu_translate(c, va, ACC_WRITE, &pa)) return false;
  // Both pages have to accept the write before either of them changes.
  if (part < size && !mmu_translate(c, va + part, ACC_WRITE, &pa2)) return false;
  if (!physical_write(c, va, pa, part, &value)) return false;
  if (part < size) return physical_write(c, va + part, pa2, size - part, (uint8_t *)&value + part);
  remember(c, va, pa, ACC_WRITE);
  return true;
}

void *mmu_atomic(cpu_t *c, uint64_t va, unsigned size, bool write) {
  uint64_t pa;
  const tlb_entry_t *e = &(write ? c->data->write : c->data->read)[TLB_INDEX(va)];
  if (likely(e->tag == (va & (PAGE_MASK | (size - 1))))) return (void *)(uintptr_t)(va + e->add);
  if (va & (size - 1)) {
    c->trap_cause = write ? CAUSE_STORE_MISALIGNED : CAUSE_LOAD_MISALIGNED;
    c->trap_value = va;
    return NULL;
  }
  enum access acc = write ? ACC_WRITE : ACC_READ;
  if (!mmu_translate(c, va, acc, &pa)) return NULL;
  if (!pa_in_ram(c, pa, size)) {
    fault(c, acc, false, va);
    return NULL;
  }
  if (write) cpu_ram_changed(c, pa, size);
  remember(c, va, pa, acc);
  return c->ram + (pa - RAM_BASE);
}

bool mmu_fetch(cpu_t *c, uint64_t pc, handler_t *decode, handler_t *page_end) {
  uint64_t pa;
  if (!mmu_translate(c, pc, ACC_EXEC, &pa)) return false;
  if (!pa_in_ram(c, pa, 2)) return fault(c, ACC_EXEC, false, pc);
  c->exec[TLB_INDEX(pc)] =
      (exec_entry_t){pc & PAGE_MASK, mmu_code_page(c, pa, decode, page_end)};
  return true;
}
