// Everything of the processor that is not translation, floating point or a hot path.
#include "cpu.h"

#include <float.h>
#include <stdlib.h>
#include <string.h>

#include "fp.h"
#include "machine.h"
#include "mmu.h"
#include "softfp.h"
#include "syscalls.h"

enum { AMO_LR = 1, AMO_SC, AMO_SWAP, AMO_ADD, AMO_XOR, AMO_AND, AMO_OR, AMO_MIN, AMO_MAX, AMO_MINU, AMO_MAXU };

// How a load or store is described in the aux byte of its op, next to log2 of the size.
enum { MEM_UNSIGNED = 4, MEM_WIDE = 8, MEM_FP = 16 };

enum csr_effect { CSR_ILLEGAL, CSR_DONE, CSR_LOOK_AGAIN };

// ---- control and status registers ----

uint64_t cpu_sstatus(const cpu_t *c) {
  return (c->sie_bit ? SSTATUS_SIE : 0) | (c->spie ? SSTATUS_SPIE : 0) | (c->spp ? SSTATUS_SPP : 0) |
         (uint64_t)c->fs << 13 | (c->sum ? SSTATUS_SUM : 0) | (c->mxr ? SSTATUS_MXR : 0) | SSTATUS_UXL |
         (c->fs == 3 ? SSTATUS_SD : 0);
}

static enum csr_effect write_sstatus(cpu_t *c, uint64_t v) {
  bool mxr = v & SSTATUS_MXR;
  bool opens = (v & SSTATUS_SIE) && !c->sie_bit;
  c->sie_bit = (v & SSTATUS_SIE) != 0;
  c->spie = (v & SSTATUS_SPIE) != 0;
  c->spp = (v & SSTATUS_SPP) != 0;
  c->fs = (uint32_t)(v >> 13 & 3);
  c->fp_ready = HOST_HAS_FLAGS && c->fs == 3 && c->frm < RMM;
  c->sum = (v & SSTATUS_SUM) != 0;
  if (mxr != c->mxr) {
    c->mxr = mxr;
    cpu_flush_tlb(c);
  }
  cpu_update_context(c);
  return opens && (c->sip & c->sie) ? CSR_LOOK_AGAIN : CSR_DONE;
}

static bool counter_allowed(cpu_t *c, uint32_t number) {
  c->clock_reads += c->prv == PRV_U;
  return c->prv == PRV_S || (c->scounteren >> (number & 31) & 1);
}

static bool csr_read(cpu_t *c, uint32_t number, uint64_t *v) {
  if ((number >> 8 & 3) > c->prv) return false;
  switch (number) {
    case 0x001: case 0x002: case 0x003:
      if (!c->fs) return false;
      *v = number == 2 ? c->frm : number == 1 ? fp_read_flags(c) : fp_read_flags(c) | c->frm << 5;
      return true;
    case 0x100: *v = cpu_sstatus(c); return true;
    case 0x104: *v = c->sie; return true;
    case 0x105: *v = c->stvec; return true;
    case 0x106: *v = c->scounteren; return true;
    case 0x10a: *v = c->senvcfg; return true;
    case 0x140: *v = c->sscratch; return true;
    case 0x141: *v = c->sepc; return true;
    case 0x142: *v = c->scause; return true;
    case 0x143: *v = c->stval; return true;
    case 0x144: *v = c->sip; return true;
    case 0x180: *v = c->satp; return true;
    case 0xc00: case 0xc02:
      if (!counter_allowed(c, number)) return false;
      *v = c->icount;
      return true;
    case 0xc01:
      if (!counter_allowed(c, number)) return false;
      *v = machine_time(c->m);
      return true;
    default: return false;
  }
}

static enum csr_effect csr_write(cpu_t *c, uint32_t number, uint64_t v) {
  if ((number >> 8 & 3) > c->prv || number >> 10 == 3) return CSR_ILLEGAL;
  switch (number) {
    case 0x001: case 0x002: case 0x003:
      if (!c->fs) return CSR_ILLEGAL;
      c->fs = 3;
      c->fp_ready = HOST_HAS_FLAGS && c->frm < RMM;
      if (number != 2) fp_write_flags(c, (uint32_t)v & 31);
      if (number != 1) fp_set_rounding(c, (uint32_t)(number == 2 ? v : v >> 5) & 7);
      return CSR_DONE;
    case 0x100: return write_sstatus(c, v);
    case 0x104:
      c->sie = v & (1u << IRQ_TIMER | 1u << 1);
      return c->sip & c->sie ? CSR_LOOK_AGAIN : CSR_DONE;
    case 0x105: c->stvec = v & ~2ull; return CSR_DONE;
    case 0x106: c->scounteren = v & 0xffffffff; return CSR_DONE;
    case 0x10a: c->senvcfg = v & 1; return CSR_DONE;
    case 0x140: c->sscratch = v; return CSR_DONE;
    case 0x141: c->sepc = v & ~1ull; return CSR_DONE;
    case 0x142: c->scause = v; return CSR_DONE;
    case 0x143: c->stval = v; return CSR_DONE;
    case 0x144:
      c->sip = (c->sip & ~2ull) | (v & 2);
      return c->sip & c->sie ? CSR_LOOK_AGAIN : CSR_DONE;
    case 0x180:
      // Sv39 without address space numbers. Writing any other mode has no effect.
      if (v >> 60 != 8 && v >> 60 != 0) return CSR_DONE;
      c->satp = v & (0xfull << 60 | 0xfffffffffffull);
      cpu_flush_tlb(c);
      return CSR_LOOK_AGAIN;
    default: return CSR_ILLEGAL;
  }
}

void cpu_take_trap(cpu_t *c, uint64_t cause, uint64_t value) {
  if (c->prv == PRV_U) c->stretches += c->icount != c->resumed_at;
  c->sepc = c->pc;
  c->scause = cause;
  c->stval = value;
  c->spp = c->prv;
  c->spie = c->sie_bit;
  c->sie_bit = 0;
  c->prv = PRV_S;
  c->lr_valid = false;
  bool vectored = (c->stvec & 1) && cause >> 63;
  c->pc = (c->stvec & ~3ull) + (vectored ? 4 * (cause & 63) : 0);
  cpu_update_context(c);
}

void cpu_init(cpu_t *c, struct machine *m, uint8_t *ram, uint64_t ram_size) {
  memset(c, 0, sizeof *c);
  c->m = m;
  c->ram = ram;
  c->ram_size = ram_size;
  c->code = calloc(ram_size >> 12, sizeof *c->code);
  c->dirty = calloc(ram_size >> 12, sizeof *c->dirty);
  c->dirty_list = calloc(ram_size >> 12, sizeof *c->dirty_list);
  if (!c->code || !c->dirty || !c->dirty_list) abort();
  c->prv = PRV_S;
  cpu_flush_tlb(c);
  cpu_update_context(c);
  fp_set_rounding(c, 0);
  fp_write_flags(c, 0);
}

void cpu_save(cpu_t *c, cpu_t *saved) {
  fp_read_flags(c);
  memcpy(saved, c, offsetof(cpu_t, data));
  mmu_begin_undo(c);
}

void cpu_restore(cpu_t *c, const cpu_t *saved) {
  mmu_undo(c);
  memcpy(c, saved, offsetof(cpu_t, data));
  cpu_update_context(c);
  fp_set_rounding(c, c->frm);
  fp_write_flags(c, c->fflags);
}

// ---- compressed instructions ----

static uint32_t bits(uint32_t v, int high, int low) { return v >> low & ((1u << (high - low + 1)) - 1); }
static uint32_t bit_to(uint32_t v, int from, int to) { return (v >> from & 1) << to; }

static uint32_t i_type(int32_t imm, uint32_t rs1, uint32_t f3, uint32_t rd, uint32_t opcode) {
  return (uint32_t)imm << 20 | rs1 << 15 | f3 << 12 | rd << 7 | opcode;
}
static uint32_t s_type(uint32_t imm, uint32_t rs2, uint32_t rs1, uint32_t f3, uint32_t opcode) {
  return (imm >> 5) << 25 | rs2 << 20 | rs1 << 15 | f3 << 12 | (imm & 31) << 7 | opcode;
}
static uint32_t r_type(uint32_t f7, uint32_t rs2, uint32_t rs1, uint32_t f3, uint32_t rd, uint32_t opcode) {
  return f7 << 25 | rs2 << 20 | rs1 << 15 | f3 << 12 | rd << 7 | opcode;
}
static uint32_t b_type(int32_t imm, uint32_t rs1, uint32_t f3) {
  uint32_t v = (uint32_t)imm;
  return bit_to(v, 12, 31) | bits(v, 10, 5) << 25 | rs1 << 15 | f3 << 12 | bits(v, 4, 1) << 8 | bit_to(v, 11, 7) | 0x63;
}
static uint32_t j_type(int32_t imm, uint32_t rd) {
  uint32_t v = (uint32_t)imm;
  return bit_to(v, 20, 31) | bits(v, 10, 1) << 21 | bit_to(v, 11, 20) | bits(v, 19, 12) << 12 | rd << 7 | 0x6f;
}

static uint32_t expand_quadrant_0(uint32_t h) {
  uint32_t rd = 8 + bits(h, 4, 2), rs1 = 8 + bits(h, 9, 7);
  uint32_t word = bits(h, 12, 10) << 3 | bit_to(h, 6, 2) | bit_to(h, 5, 6);
  uint32_t twin = bits(h, 12, 10) << 3 | bits(h, 6, 5) << 6;
  switch (h >> 13) {
    case 0: {
      uint32_t imm = bits(h, 12, 11) << 4 | bits(h, 10, 7) << 6 | bit_to(h, 6, 2) | bit_to(h, 5, 3);
      return imm ? i_type((int32_t)imm, 2, 0, rd, 0x13) : 0;
    }
    case 1: return i_type((int32_t)twin, rs1, 3, rd, 0x07);
    case 2: return i_type((int32_t)word, rs1, 2, rd, 0x03);
    case 3: return i_type((int32_t)twin, rs1, 3, rd, 0x03);
    case 5: return s_type(twin, rd, rs1, 3, 0x27);
    case 6: return s_type(word, rd, rs1, 2, 0x23);
    case 7: return s_type(twin, rd, rs1, 3, 0x23);
    default: return 0;
  }
}

static uint32_t expand_arithmetic(uint32_t h, int32_t imm) {
  uint32_t rd = 8 + bits(h, 9, 7), rs2 = 8 + bits(h, 4, 2), shift = (uint32_t)imm & 63;
  switch (bits(h, 11, 10)) {
    case 0: return i_type((int32_t)shift, rd, 5, rd, 0x13);
    case 1: return i_type((int32_t)(shift | 0x400), rd, 5, rd, 0x13);
    case 2: return i_type(imm, rd, 7, rd, 0x13);
  }
  switch (bits(h, 12, 12) << 2 | bits(h, 6, 5)) {
    case 0: return r_type(32, rs2, rd, 0, rd, 0x33);
    case 1: return r_type(0, rs2, rd, 4, rd, 0x33);
    case 2: return r_type(0, rs2, rd, 6, rd, 0x33);
    case 3: return r_type(0, rs2, rd, 7, rd, 0x33);
    case 4: return r_type(32, rs2, rd, 0, rd, 0x3b);
    case 5: return r_type(0, rs2, rd, 0, rd, 0x3b);
    default: return 0;
  }
}

static uint32_t expand_quadrant_1(uint32_t h) {
  uint32_t rd = bits(h, 11, 7), rs1 = 8 + bits(h, 9, 7);
  int32_t imm = (int32_t)(bits(h, 6, 2) | bit_to(h, 12, 5));
  imm = (imm ^ 32) - 32;
  switch (h >> 13) {
    case 0: return i_type(imm, rd, 0, rd, 0x13);
    case 1: return rd ? i_type(imm, rd, 0, rd, 0x1b) : 0;
    case 2: return i_type(imm, 0, 0, rd, 0x13);
    case 3:
      if (rd == 2) {
        int32_t v = (int32_t)(bit_to(h, 12, 9) | bit_to(h, 6, 4) | bit_to(h, 5, 6) | bits(h, 4, 3) << 7 | bit_to(h, 2, 5));
        v = (v ^ 512) - 512;
        return v ? i_type(v, 2, 0, 2, 0x13) : 0;
      }
      return imm ? (uint32_t)imm << 12 | rd << 7 | 0x37 : 0;
    case 4: return expand_arithmetic(h, imm);
    case 5: {
      int32_t v = (int32_t)(bit_to(h, 12, 11) | bit_to(h, 11, 4) | bits(h, 10, 9) << 8 | bit_to(h, 8, 10) |
                            bit_to(h, 7, 6) | bit_to(h, 6, 7) | bits(h, 5, 3) << 1 | bit_to(h, 2, 5));
      return j_type((v ^ 2048) - 2048, 0);
    }
    default: {
      int32_t v = (int32_t)(bit_to(h, 12, 8) | bits(h, 11, 10) << 3 | bits(h, 6, 5) << 6 | bits(h, 4, 3) << 1 | bit_to(h, 2, 5));
      return b_type((v ^ 256) - 256, rs1, h >> 13 == 6 ? 0 : 1);
    }
  }
}

static uint32_t expand_quadrant_2(uint32_t h) {
  uint32_t rd = bits(h, 11, 7), rs2 = bits(h, 6, 2);
  uint32_t twin = bit_to(h, 12, 5) | bits(h, 6, 5) << 3 | bits(h, 4, 2) << 6;
  uint32_t word = bit_to(h, 12, 5) | bits(h, 6, 4) << 2 | bits(h, 3, 2) << 6;
  uint32_t store_twin = bits(h, 12, 10) << 3 | bits(h, 9, 7) << 6;
  uint32_t store_word = bits(h, 12, 9) << 2 | bits(h, 8, 7) << 6;
  switch (h >> 13) {
    case 0: return i_type((int32_t)(rs2 | bit_to(h, 12, 5)), rd, 1, rd, 0x13);
    case 1: return i_type((int32_t)twin, 2, 3, rd, 0x07);
    case 2: return rd ? i_type((int32_t)word, 2, 2, rd, 0x03) : 0;
    case 3: return rd ? i_type((int32_t)twin, 2, 3, rd, 0x03) : 0;
    case 4:
      if (!(h >> 12 & 1)) {
        if (!rs2) return rd ? i_type(0, rd, 0, 0, 0x67) : 0;
        return i_type(0, rs2, 0, rd, 0x13);
      }
      if (rs2) return r_type(0, rs2, rd, 0, rd, 0x33);
      return rd ? i_type(0, rd, 0, 1, 0x67) : 0x00100073;
    case 5: return s_type(store_twin, rs2, 2, 3, 0x27);
    case 6: return s_type(store_word, rs2, 2, 2, 0x23);
    default: return s_type(store_twin, rs2, 2, 3, 0x23);
  }
}

// Returns the 32-bit instruction with the same meaning, or 0 if there is none.
static uint32_t expand_compressed(uint32_t h) {
  switch (h & 3) {
    case 0: return expand_quadrant_0(h);
    case 1: return expand_quadrant_1(h);
    default: return expand_quadrant_2(h);
  }
}

// ---- the interpreter, twice ----

static inline uint64_t pc_of(const cpu_t *c, const op_t *op) {
  return c->page_va + (uint64_t)((const char *)op - (const char *)c->page->ops) / (sizeof(op_t) / 2);
}

static inline const op_t *enter(cpu_t *c, uint64_t pc) {
  const exec_entry_t *e = &c->exec[TLB_INDEX(pc)];
  if (unlikely(e->tag != (pc & PAGE_MASK))) return NULL;
  c->page = e->page;
  c->page_va = e->tag;
  return &e->page->ops[(pc & (PAGE_SIZE - 1)) >> 1];
}

static uint32_t raw_insn(const code_page_t *page, const op_t *op) {
  size_t offset = (size_t)(op - page->ops) * 2;
  uint32_t insn = 0;
  memcpy(&insn, page->data + offset, 2);
  if ((insn & 3) != 3) return insn;
  if (offset == PAGE_SIZE - 2) return page->cross_insn;
  memcpy(&insn, page->data + offset, 4);
  return insn;
}

// Of a 32-bit instruction, or a compressed one that was expanded to that form.
static uint8_t what_it_touches(uint32_t insn) {
  switch (insn & 0x7f) {
    case 0x03: case 0x07: return TOUCH_READ;
    case 0x23: case 0x27: return TOUCH_WRITE;
    case 0x2f: return TOUCH_ATOMIC;
    case 0x73: return insn == 0x73 ? TOUCH_KERNEL : TOUCH_NOTHING;
    default: return TOUCH_NOTHING;
  }
}

#define TRACED 0
#define FN(name) name
#include "interp.inc"
#undef TRACED
#undef FN

#define TRACED 1
#define FN(name) name##_traced
#include "interp.inc"
#undef TRACED
#undef FN
