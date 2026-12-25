#ifndef HEISENBOX_MMU_H
#define HEISENBOX_MMU_H

#include "cpu.h"

// Each of these returns false (or null) after filling in trap_cause and trap_value.
bool mmu_translate(cpu_t *c, uint64_t va, enum access acc, uint64_t *pa);
bool mmu_read(cpu_t *c, uint64_t va, unsigned size, uint64_t *out);
bool mmu_write(cpu_t *c, uint64_t va, unsigned size, uint64_t value);
void *mmu_atomic(cpu_t *c, uint64_t va, unsigned size, bool write);

void mmu_begin_undo(cpu_t *c);
void mmu_undo(cpu_t *c);

// Makes the page of pc executable: afterwards the lookup in c->exec succeeds.
bool mmu_fetch(cpu_t *c, uint64_t pc, handler_t *decode, handler_t *page_end);
code_page_t *mmu_code_page(cpu_t *c, uint64_t pa, handler_t *decode, handler_t *page_end);

#endif
