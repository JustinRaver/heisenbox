// The instruction interpreter. This file is compiled twice: once plain, and once with
// TRACED set, where every memory access of user code is reported to the machine.
//
// Each decoded instruction holds a pointer to its handler. A handler does its work and
// tail-calls the next one, so the processor runs through a chain of jumps without ever
// returning to a loop. `n` counts the instructions that may still run after this one; the
// chain stops exactly when it is used up, which is what makes an interrupt land on the
// same instruction in every run.

#define H(name) static PRESERVE_NONE void FN(name)(const op_t *op, cpu_t *c, int64_t n)
#define GO(name) MUSTTAIL return FN(name)(op, c, n)
#define DISPATCH() MUSTTAIL return op->fn(op, c, n)

#define NEXT(slots)                  \
  do {                               \
    op += (slots);                   \
    if (unlikely(--n < 0)) GO(stop); \
    DISPATCH();                      \
  } while (0)

#define X(r) (c->x[r])
#define PC() pc_of(c, op)
#define RETIRED() (c->end - 1 - (uint64_t)n)

// Defines the handler for the 2-byte and the 4-byte form of an instruction. L is the number
// of slots to the next one. As a constant it costs nothing; read from the op it would put a
// memory access into the chain that leads from each instruction to the next.
#define BOTH(name, ...)                     \
  H(name##_c) {                             \
    enum { L = 1 };                         \
    __VA_ARGS__                             \
  }                                         \
  H(name##_w) {                             \
    enum { L = 2 };                         \
    __VA_ARGS__                             \
  }

// What user code does with memory, and what the kernel does with the memory of a program: before
// that it always sets SUM.
#define IS_TRACED(va) (TRACED && (c->prv == PRV_U || (c->sum && !((va) >> 38))))

#if TRACED
#define ONLY_BYTES(size, v) ((v) & ~0ull >> (64 - 8 * (size)))
#define TRACE_ACCESS_AT(pc, va, size, kind, value, old, has_sign)                                     \
  do {                                                                                                \
    if (IS_TRACED(va))                                                                                \
      machine_user_access(c, &(access_t){pc, va, ONLY_BYTES(size, value), ONLY_BYTES(size, old),      \
                                         (uint8_t)(size), (kind), has_sign, c->prv != PRV_U});        \
  } while (0)
#define TRACE_ACCESS(va, size, kind, value, old) TRACE_ACCESS_AT(PC(), va, size, kind, value, old, false)
#define TRACE_CALL(target, back) \
  do {                           \
    if (c->prv == PRV_U) machine_user_call(c, target, back); \
  } while (0)
#define TRACE_FAULT()                               \
  do {                                              \
    if (c->prv == PRV_U) machine_user_fault(c);     \
  } while (0)
#else
#define TRACE_ACCESS_AT(pc, va, size, kind, value, old, has_sign) (void)0
#define TRACE_ACCESS(va, size, kind, value, old) (void)0
#define TRACE_CALL(target, back) (void)0
#define TRACE_FAULT() (void)0
#endif

static handler_t FN(decode), FN(page_end), FN(trap), FN(jump);

H(stop) {
  c->pc = PC();
  c->icount = RETIRED();
}

// Continues at c->pc, whatever has to be looked up for that.
H(jump) {
  for (;;) {
    if (unlikely(n < 0)) {
      c->icount = RETIRED();
      return;
    }
    op = enter(c, c->pc);
    if (likely(op != NULL)) DISPATCH();
    if (!mmu_fetch(c, c->pc, FN(decode), FN(page_end))) {
      TRACE_FAULT();
      cpu_take_trap(c, c->trap_cause, c->trap_value);
      n--;
    }
  }
}

H(page_end) {
  c->pc = PC();
  GO(jump);
}

// The current instruction raised the exception in trap_cause and trap_value.
H(trap) {
  c->pc = PC();
  c->icount = RETIRED();
  TRACE_FAULT();
  cpu_take_trap(c, c->trap_cause, c->trap_value);
  n--;
  GO(jump);
}

H(illegal) {
  c->trap_cause = CAUSE_ILLEGAL;
  c->trap_value = raw_insn(c->page, op);
  GO(trap);
}

// ---- arithmetic ----

#define ALU_RR(name, expr) \
  BOTH(name, uint64_t a = X(op->rs1), b = X(op->rs2); X(op->rd) = (expr); NEXT(L);)
#define ALU_RI(name, expr) \
  BOTH(name, uint64_t a = X(op->rs1); int64_t imm = op->imm; X(op->rd) = (expr); NEXT(L);)
#define SEXT32(v) ((uint64_t)(int64_t)(int32_t)(uint32_t)(v))

ALU_RI(addi, a + (uint64_t)imm)
ALU_RI(slti, (int64_t)a < imm)
ALU_RI(sltiu, a < (uint64_t)imm)
ALU_RI(xori, a ^ (uint64_t)imm)
ALU_RI(ori, a | (uint64_t)imm)
ALU_RI(andi, a & (uint64_t)imm)
ALU_RI(slli, a << imm)
ALU_RI(srli, a >> imm)
ALU_RI(srai, (uint64_t)((int64_t)a >> imm))
ALU_RI(addiw, SEXT32(a + (uint64_t)imm))
ALU_RI(slliw, SEXT32((uint32_t)a << imm))
ALU_RI(srliw, SEXT32((uint32_t)a >> imm))
ALU_RI(sraiw, SEXT32((int32_t)a >> imm))

ALU_RR(add, a + b)
ALU_RR(sub, a - b)
ALU_RR(sll, a << (b & 63))
ALU_RR(slt, (int64_t)a < (int64_t)b)
ALU_RR(sltu, a < b)
ALU_RR(xor, a ^ b)
ALU_RR(srl, a >> (b & 63))
ALU_RR(sra, (uint64_t)((int64_t)a >> (b & 63)))
ALU_RR(or, a | b)
ALU_RR(and, a & b)
ALU_RR(addw, SEXT32(a + b))
ALU_RR(subw, SEXT32(a - b))
ALU_RR(sllw, SEXT32((uint32_t)a << (b & 31)))
ALU_RR(srlw, SEXT32((uint32_t)a >> (b & 31)))
ALU_RR(sraw, SEXT32((int32_t)a >> (b & 31)))

ALU_RR(mul, a * b)
ALU_RR(mulh, (uint64_t)(((__int128)(int64_t)a * (int64_t)b) >> 64))
ALU_RR(mulhsu, (uint64_t)(((__int128)(int64_t)a * (__int128)b) >> 64))
ALU_RR(mulhu, (uint64_t)(((unsigned __int128)a * b) >> 64))
ALU_RR(mulw, SEXT32((uint32_t)a * (uint32_t)b))
ALU_RR(div, b == 0 ? ~0ull : (int64_t)b == -1 ? 0 - a : (uint64_t)((int64_t)a / (int64_t)b))
ALU_RR(divu, b == 0 ? ~0ull : a / b)
ALU_RR(rem, b == 0 ? a : (int64_t)b == -1 ? 0 : (uint64_t)((int64_t)a % (int64_t)b))
ALU_RR(remu, b == 0 ? a : a % b)
ALU_RR(divw, (int32_t)b == 0 ? ~0ull : (int32_t)b == -1 ? SEXT32(0 - (uint32_t)a) : SEXT32((int32_t)a / (int32_t)b))
ALU_RR(divuw, (uint32_t)b == 0 ? ~0ull : SEXT32((uint32_t)a / (uint32_t)b))
ALU_RR(remw, (int32_t)b == 0 ? SEXT32(a) : (int32_t)b == -1 ? 0 : SEXT32((int32_t)a % (int32_t)b))
ALU_RR(remuw, (uint32_t)b == 0 ? SEXT32(a) : SEXT32((uint32_t)a % (uint32_t)b))

BOTH(li, X(op->rd) = (uint64_t)(int64_t)op->imm; NEXT(L);)
BOTH(mv, X(op->rd) = X(op->rs1); NEXT(L);)
BOTH(nop, NEXT(L);)
H(auipc) {
  X(op->rd) = PC() + (uint64_t)(int64_t)op->imm;
  NEXT(2);
}

// ---- jumps ----
// "near" forms stay on the page: their immediate counts slots, and following them is one
// addition. The others go through the table of executable pages.

#define BRANCH(name, cond)                                 \
  BOTH(name##_near, uint64_t a = X(op->rs1), b = X(op->rs2); \
       if (cond) NEXT(op->imm); NEXT(L);)                  \
  BOTH(name##_far, uint64_t a = X(op->rs1), b = X(op->rs2);  \
       if (!(cond)) NEXT(L);                               \
       c->pc = PC() + (uint64_t)(int64_t)op->imm; n--; GO(jump);)

BRANCH(beq, a == b)
BRANCH(bne, a != b)
BRANCH(blt, (int64_t)a < (int64_t)b)
BRANCH(bge, (int64_t)a >= (int64_t)b)
BRANCH(bltu, a < b)
BRANCH(bgeu, a >= b)

// The registers tell calls and returns apart: a call leaves the way back in x1. Any other jump
// may lead to a function too, by way of a stub for a shared library or as the last thing that
// a function does.

BOTH(jal_near, uint64_t back = PC() + 2 * L; X(op->rd) = back;
     if (op->rd == 1) TRACE_CALL(PC() + 2 * (uint64_t)(int64_t)op->imm, back);
     NEXT(op->imm);)
BOTH(j_near, TRACE_CALL(PC() + 2 * (uint64_t)(int64_t)op->imm, PC() + 2 * (uint64_t)(int64_t)op->imm);
     NEXT(op->imm);)
BOTH(jal_far, uint64_t pc = PC(); X(op->rd) = pc + 2 * L; c->pc = pc + (uint64_t)(int64_t)op->imm;
     TRACE_CALL(c->pc, op->rd == 1 ? pc + 2 * L : c->pc);
     n--; GO(jump);)
BOTH(jalr, uint64_t to = (X(op->rs1) + (uint64_t)(int64_t)op->imm) & ~1ull;
     X(op->rd) = PC() + 2 * L;
     TRACE_CALL(to, op->rd == 1 ? PC() + 2 * L : op->rd == 32 && op->rs1 == 1 ? 0 : to);
     if (likely(to - c->page_va < PAGE_SIZE)) {
       op = &c->page->ops[(to & (PAGE_SIZE - 1)) >> 1];
       if (unlikely(--n < 0)) GO(stop);
       DISPATCH();
     } c->pc = to;
     n--; GO(jump);)

// ---- memory ----
// aux holds log2 of the size and the MEM_ flags.

H(load_slow) {
  unsigned size = 1u << (op->aux & 3);
  uint64_t v, va = X(op->rs1) + (uint64_t)(int64_t)op->imm;
  if (!mmu_read(c, va, size, &v)) GO(trap);
  TRACE_ACCESS_AT(PC(), va, size, ACCESS_READ, v, v, !(op->aux & (MEM_UNSIGNED | MEM_FP)));
  if (op->aux & MEM_FP) {
    c->f[op->rd] = size == 4 ? v | 0xffffffff00000000ull : v;
  } else {
    if (!(op->aux & MEM_UNSIGNED)) {
      unsigned shift = 64 - 8 * size;
      v = (uint64_t)((int64_t)(v << shift) >> shift);
    }
    X(op->rd) = v;
  }
  if (unlikely(c->m->stop_now)) {
    op += op->aux & MEM_WIDE ? 2 : 1;
    n--;
    GO(stop);
  }
  if (op->aux & MEM_WIDE) NEXT(2);
  NEXT(1);
}

H(store_slow) {
  unsigned size = 1u << (op->aux & 3);
  uint64_t va = X(op->rs1) + (uint64_t)(int64_t)op->imm;
  uint64_t v = op->aux & MEM_FP ? c->f[op->rs2] : X(op->rs2), old = 0;
  if (IS_TRACED(va)) cpu_peek(c, c->satp, va, &old, size);
  if (!mmu_write(c, va, size, v)) GO(trap);
  TRACE_ACCESS(va, size, ACCESS_WRITE, v, old);
  if (unlikely(c->reenter || c->m->stop_now)) {
    c->reenter = false;
    c->pc = PC() + (op->aux & MEM_WIDE ? 4 : 2);
    c->icount = RETIRED() + 1;
    return;
  }
  if (op->aux & MEM_WIDE) NEXT(2);
  NEXT(1);
}

#define LOAD(name, type, assign)                                               \
  BOTH(name, uint64_t va = X(op->rs1) + (uint64_t)(int64_t)op->imm;            \
       const tlb_entry_t *e = &c->data->read[TLB_INDEX(va)];                   \
       if (unlikely(TRACED || e->tag != (va & (PAGE_MASK | (sizeof(type) - 1))))) GO(load_slow); \
       type v = *(const type *)(uintptr_t)(va + e->add); assign; NEXT(L);)
#define STORE(name, type, value)                                               \
  BOTH(name, uint64_t va = X(op->rs1) + (uint64_t)(int64_t)op->imm;            \
       const tlb_entry_t *e = &c->data->write[TLB_INDEX(va)];                  \
       if (unlikely(TRACED || e->tag != (va & (PAGE_MASK | (sizeof(type) - 1))))) GO(store_slow); \
       *(type *)(uintptr_t)(va + e->add) = (type)(value); NEXT(L);)

LOAD(lb, int8_t, X(op->rd) = (uint64_t)(int64_t)v)
LOAD(lh, int16_t, X(op->rd) = (uint64_t)(int64_t)v)
LOAD(lw, int32_t, X(op->rd) = (uint64_t)(int64_t)v)
LOAD(ld, uint64_t, X(op->rd) = v)
LOAD(lbu, uint8_t, X(op->rd) = v)
LOAD(lhu, uint16_t, X(op->rd) = v)
LOAD(lwu, uint32_t, X(op->rd) = v)
STORE(sb, uint8_t, X(op->rs2))
STORE(sh, uint16_t, X(op->rs2))
STORE(sw, uint32_t, X(op->rs2))
STORE(sd, uint64_t, X(op->rs2))

// ---- atomics ----

H(atomic_done) {
  if (unlikely(c->reenter)) {
    c->reenter = false;
    c->pc = PC() + 4;
    c->icount = RETIRED() + 1;
    return;
  }
  NEXT(2);
}

H(atomic) {
  unsigned size = op->aux & 1 ? 8 : 4;
  unsigned what = op->aux >> 1;
  uint64_t va = X(op->rs1);
  if (what == AMO_LR) {
    void *p = mmu_atomic(c, va, size, false);
    if (!p) GO(trap);
    uint64_t v = size == 8 ? *(uint64_t *)p : SEXT32(*(uint32_t *)p);
    TRACE_ACCESS(va, size, ACCESS_ATOMIC_READ, v, v);
    c->lr_addr = va, c->lr_value = v, c->lr_valid = true, c->lr_pc = PC();
    X(op->rd) = v;
    NEXT(2);
  }
  // A store-conditional without a reservation must still raise the page fault it would have.
  void *p = mmu_atomic(c, va, size, true);
  if (!p) GO(trap);
  uint64_t old = size == 8 ? *(uint64_t *)p : SEXT32(*(uint32_t *)p);
  uint64_t b = X(op->rs2), v;
  if (what == AMO_SC) {
    bool ok = c->lr_valid && c->lr_addr == va && c->lr_value == old;
    c->lr_valid = false;
    if (ok) {
      // Both halves count as one instruction, the first one. A thread that is stopped between
      // them has to begin again, which is the same as being stopped before.
      TRACE_ACCESS_AT((c->lr_pc ^ PC()) & PAGE_MASK ? PC() : c->lr_pc, va, size, ACCESS_ATOMIC, b, old, false);
      if (size == 8) *(uint64_t *)p = b;
      else *(uint32_t *)p = (uint32_t)b;
    }
    X(op->rd) = !ok;
    GO(atomic_done);
  }
  int64_t sa = (int64_t)old, sb = size == 8 ? (int64_t)b : (int32_t)b;
  uint64_t ub = size == 8 ? b : (uint32_t)b, ua = size == 8 ? old : (uint32_t)old;
  switch (what) {
    case AMO_SWAP: v = b; break;
    case AMO_ADD: v = old + b; break;
    case AMO_XOR: v = old ^ b; break;
    case AMO_AND: v = old & b; break;
    case AMO_OR: v = old | b; break;
    case AMO_MIN: v = sa < sb ? old : b; break;
    case AMO_MAX: v = sa > sb ? old : b; break;
    case AMO_MINU: v = ua < ub ? old : b; break;
    default: v = ua > ub ? old : b; break;
  }
  TRACE_ACCESS(va, size, ACCESS_ATOMIC, v, old);
  if (size == 8) *(uint64_t *)p = v;
  else *(uint32_t *)p = (uint32_t)v;
  X(op->rd) = old;
  GO(atomic_done);
}

// ---- floating point ----

H(fp_off) {
  if (c->fs == 0) GO(illegal);
  c->fs = 3;
  fp_set_rounding(c, c->frm);
  DISPATCH();
}
#define NEED_FP() if (unlikely(c->fs != 3)) GO(fp_off)

BOTH(flw, NEED_FP(); uint64_t va = X(op->rs1) + (uint64_t)(int64_t)op->imm;
     const tlb_entry_t *e = &c->data->read[TLB_INDEX(va)];
     if (unlikely(TRACED || e->tag != (va & (PAGE_MASK | 3)))) GO(load_slow);
     c->f[op->rd] = *(const uint32_t *)(uintptr_t)(va + e->add) | 0xffffffff00000000ull; NEXT(L);)
BOTH(fld, NEED_FP(); uint64_t va = X(op->rs1) + (uint64_t)(int64_t)op->imm;
     const tlb_entry_t *e = &c->data->read[TLB_INDEX(va)];
     if (unlikely(TRACED || e->tag != (va & (PAGE_MASK | 7)))) GO(load_slow);
     c->f[op->rd] = *(const uint64_t *)(uintptr_t)(va + e->add); NEXT(L);)
BOTH(fsw, NEED_FP(); uint64_t va = X(op->rs1) + (uint64_t)(int64_t)op->imm;
     const tlb_entry_t *e = &c->data->write[TLB_INDEX(va)];
     if (unlikely(TRACED || e->tag != (va & (PAGE_MASK | 3)))) GO(store_slow);
     *(uint32_t *)(uintptr_t)(va + e->add) = (uint32_t)c->f[op->rs2]; NEXT(L);)
BOTH(fsd, NEED_FP(); uint64_t va = X(op->rs1) + (uint64_t)(int64_t)op->imm;
     const tlb_entry_t *e = &c->data->write[TLB_INDEX(va)];
     if (unlikely(TRACED || e->tag != (va & (PAGE_MASK | 7)))) GO(store_slow);
     *(uint64_t *)(uintptr_t)(va + e->add) = c->f[op->rs2]; NEXT(L);)

H(fp) {
  NEED_FP();
  if (!fp_execute(c, raw_insn(c->page, op))) GO(illegal);
  NEXT(2);
}

// The common double operations run right here, unless the result needs special care.
#define FAST_D(name, expr)                                                       \
  H(name) {                                                                      \
    if (unlikely(!c->fp_ready)) GO(fp);                                          \
    double a = as_double(c->f[op->rs1]), b = as_double(c->f[op->rs2]);           \
    double r = (expr);                                                           \
    if (unlikely(!(__builtin_fabs(r) > DBL_MIN))) GO(fp);                        \
    c->f[op->rd] = as_bits(r);                                                   \
    NEXT(2);                                                                     \
  }
FAST_D(fadd_d, a + b)
FAST_D(fsub_d, a - b)
FAST_D(fmul_d, a * b)
FAST_D(fdiv_d, a / b)

// ---- system ----

H(ecall) {
  if (c->prv == PRV_U) {
    c->trap_cause = CAUSE_ECALL_U;
    c->trap_value = 0;
    c->surprises |= syscall_brings_surprises(X(17), &X(10));
#if TRACED
    machine_user_syscall(c, PC());
#endif
    GO(trap);
  }
  c->pc = PC() + 4;
  c->icount = RETIRED() + 1;
  machine_sbi_call(c->m);
}

H(ebreak) {
  c->trap_cause = CAUSE_BREAKPOINT;
  c->trap_value = PC();
  GO(trap);
}

// Instructions that change the translation, the privilege or the interrupts leave the chain,
// so that the main loop looks at everything afresh.
H(sret) {
  if (c->prv != PRV_S) GO(illegal);
  c->sie_bit = c->spie;
  c->spie = 1;
  c->prv = (uint32_t)c->spp;
  c->spp = PRV_U;
  cpu_update_context(c);
  c->pc = c->sepc;
  if (TRACED && c->prv == PRV_U) machine_user_resumed(c);
  n--;
  c->resumed_at = RETIRED();
  if (unlikely(c->sip & c->sie)) {
    c->icount = RETIRED();
    return;
  }
  GO(jump);
}

H(wfi) {
  if (c->prv != PRV_S) GO(illegal);
  c->wfi = true;
  c->pc = PC() + 4;
  c->icount = RETIRED() + 1;
}

H(sfence_vma) {
  if (c->prv != PRV_S) GO(illegal);
  cpu_flush_tlb(c);
  c->pc = PC() + 4;
  n--;
  GO(jump);
}

H(csr) {
  uint32_t number = (uint32_t)op->imm, kind = op->aux;
  uint64_t arg = kind & 4 ? op->rs1 : X(op->rs1), old = 0;
  bool writes = (kind & 3) == 1 || op->rs1 != 0;
  bool reads = (kind & 3) != 1 || op->rd != 32;
  c->icount = RETIRED();
  if (reads && !csr_read(c, number, &old)) GO(illegal);
  if (writes) {
    uint64_t v = (kind & 3) == 1 ? arg : (kind & 3) == 2 ? old | arg : old & ~arg;
    enum csr_effect effect = csr_write(c, number, v);
    if (effect == CSR_ILLEGAL) GO(illegal);
    X(op->rd) = old;
    if (effect == CSR_LOOK_AGAIN) {
      c->pc = PC() + 4;
      c->icount = RETIRED() + 1;
      return;
    }
    NEXT(2);
  }
  X(op->rd) = old;
  NEXT(2);
}

// ---- scheduling points ----
// An instruction at which the search may want to switch threads. The real handler waits in
// the side table of the page.
H(point) {
  const behind_t *b = &c->page->behind[op - c->page->ops];
  if (c->prv == PRV_U && machine_point(c, b, op, PC())) {
    c->pc = PC();
    c->icount = RETIRED();
    return;
  }
  MUSTTAIL return b->fn(op, c, n);
}

// ---- decoding ----

#define PICK(name) (wide ? FN(name##_w) : FN(name##_c))
#define DEST(r) ((uint8_t)((r) ? (r) : 32))

static void FN(decode_branch)(op_t *o, uint32_t slot, bool wide, uint32_t f3, int32_t imm) {
  int64_t target = (int64_t)slot * 2 + imm;
  bool near = target >= 0 && target < (int64_t)PAGE_SIZE;
  o->imm = near ? imm / 2 : imm;
  handler_t *const table[8][2] = {
      {PICK(beq_far), PICK(beq_near)},   {PICK(bne_far), PICK(bne_near)}, {0}, {0},
      {PICK(blt_far), PICK(blt_near)},   {PICK(bge_far), PICK(bge_near)},
      {PICK(bltu_far), PICK(bltu_near)}, {PICK(bgeu_far), PICK(bgeu_near)},
  };
  o->fn = table[f3][near];
}

static void FN(decode_jal)(op_t *o, uint32_t slot, bool wide, int32_t imm) {
  int64_t target = (int64_t)slot * 2 + imm;
  bool near = target >= 0 && target < (int64_t)PAGE_SIZE;
  o->imm = near ? imm / 2 : imm;
  o->fn = !near ? PICK(jal_far) : o->rd == 32 ? PICK(j_near) : PICK(jal_near);
}

static handler_t *FN(decode_op_imm)(op_t *o, bool wide, uint32_t f3, uint32_t insn) {
  switch (f3) {
    case 0:
      if (o->rs1 == 0) return PICK(li);
      return o->imm == 0 ? PICK(mv) : PICK(addi);
    case 1: o->imm &= 63; return insn >> 26 ? NULL : PICK(slli);
    case 2: return PICK(slti);
    case 3: return PICK(sltiu);
    case 4: return PICK(xori);
    case 5:
      o->imm &= 63;
      return insn >> 26 == 0 ? PICK(srli) : insn >> 26 == 16 ? PICK(srai) : NULL;
    case 6: return PICK(ori);
    default: return PICK(andi);
  }
}

// Decodes a 32-bit instruction. Compressed ones have been expanded before; `wide` is false
// for them. Returns with o->fn null for an instruction that does not exist.
static void FN(decode_insn)(op_t *o, uint32_t insn, uint32_t slot, bool wide) {
  uint32_t f3 = insn >> 12 & 7, f7 = insn >> 25;
  uint32_t rd = insn >> 7 & 31;
  o->rd = DEST(rd);
  o->rs1 = insn >> 15 & 31;
  o->rs2 = insn >> 20 & 31;
  o->aux = 0;
  o->imm = (int32_t)insn >> 20;
  o->fn = NULL;
  switch (insn & 0x7f) {
    case 0x03: {
      handler_t *const table[8] = {PICK(lb), PICK(lh), PICK(lw), PICK(ld), PICK(lbu), PICK(lhu), PICK(lwu)};
      o->aux = (uint8_t)(f3 | (wide ? MEM_WIDE : 0));
      o->fn = table[f3];
      break;
    }
    case 0x07:
      if (f3 != 2 && f3 != 3) break;
      o->rd = (uint8_t)rd;
      o->aux = (uint8_t)(f3 | MEM_FP | (wide ? MEM_WIDE : 0));
      o->fn = f3 == 2 ? PICK(flw) : PICK(fld);
      break;
    case 0x0f: o->fn = f3 <= 1 ? PICK(nop) : NULL; break;
    case 0x13: o->fn = FN(decode_op_imm)(o, wide, f3, insn); break;
    case 0x17:
      o->imm = (int32_t)(insn & 0xfffff000);
      o->fn = FN(auipc);
      break;
    case 0x1b:
      switch (f3) {
        case 0: o->fn = PICK(addiw); break;
        case 1: o->fn = f7 ? NULL : PICK(slliw); break;
        case 5: o->fn = f7 == 0 ? PICK(srliw) : f7 == 32 ? PICK(sraiw) : NULL; break;
      }
      if (f3) o->imm &= 31;
      break;
    case 0x23: {
      handler_t *const table[8] = {PICK(sb), PICK(sh), PICK(sw), PICK(sd)};
      o->imm = (int32_t)(insn & 0xfe000000) >> 20 | (int32_t)rd;
      o->aux = (uint8_t)(f3 | (wide ? MEM_WIDE : 0));
      o->fn = table[f3];
      break;
    }
    case 0x27:
      if (f3 != 2 && f3 != 3) break;
      o->imm = (int32_t)(insn & 0xfe000000) >> 20 | (int32_t)rd;
      o->aux = (uint8_t)(f3 | MEM_FP | (wide ? MEM_WIDE : 0));
      o->fn = f3 == 2 ? PICK(fsw) : PICK(fsd);
      break;
    case 0x2f: {
      static const int8_t kinds[32] = {
          [0] = AMO_ADD, [1] = AMO_SWAP, [2] = AMO_LR,   [3] = AMO_SC,   [4] = AMO_XOR,  [8] = AMO_OR,
          [12] = AMO_AND, [16] = AMO_MIN, [20] = AMO_MAX, [24] = AMO_MINU, [28] = AMO_MAXU};
      int kind = kinds[insn >> 27];
      if ((f3 != 2 && f3 != 3) || !kind || (kind == AMO_LR && o->rs2)) break;
      o->aux = (uint8_t)(kind << 1 | (f3 == 3));
      o->fn = FN(atomic);
      break;
    }
    case 0x33: {
      if (f7 == 0) {
        handler_t *const table[8] = {PICK(add), PICK(sll), PICK(slt), PICK(sltu), PICK(xor), PICK(srl), PICK(or), PICK(and)};
        o->fn = table[f3];
      } else if (f7 == 32) {
        o->fn = f3 == 0 ? PICK(sub) : f3 == 5 ? PICK(sra) : NULL;
      } else if (f7 == 1) {
        handler_t *const table[8] = {PICK(mul), PICK(mulh), PICK(mulhsu), PICK(mulhu), PICK(div), PICK(divu), PICK(rem), PICK(remu)};
        o->fn = table[f3];
      }
      break;
    }
    case 0x37:
      o->imm = (int32_t)(insn & 0xfffff000);
      o->fn = PICK(li);
      break;
    case 0x3b:
      if (f7 == 0) {
        o->fn = f3 == 0 ? PICK(addw) : f3 == 1 ? PICK(sllw) : f3 == 5 ? PICK(srlw) : NULL;
      } else if (f7 == 32) {
        o->fn = f3 == 0 ? PICK(subw) : f3 == 5 ? PICK(sraw) : NULL;
      } else if (f7 == 1) {
        handler_t *const table[8] = {PICK(mulw), NULL, NULL, NULL, PICK(divw), PICK(divuw), PICK(remw), PICK(remuw)};
        o->fn = table[f3];
      }
      break;
    case 0x43: case 0x47: case 0x4b: case 0x4f:
      o->fn = FN(fp);
      break;
    case 0x53:
      o->fn = FN(fp);
      if (f3 == 7) {  // rounding mode "dynamic", as compilers emit it
        o->rd = (uint8_t)rd;
        if (f7 == 1) o->fn = FN(fadd_d);
        if (f7 == 5) o->fn = FN(fsub_d);
        if (f7 == 9) o->fn = FN(fmul_d);
        if (f7 == 13) o->fn = FN(fdiv_d);
      }
      break;
    case 0x63:
      o->imm = (int32_t)(insn & 0x80000000) >> 19 | (int32_t)((insn & 0x80) << 4 | (insn >> 20 & 0x7e0) | (insn >> 7 & 0x1e));
      if (f3 != 2 && f3 != 3) FN(decode_branch)(o, slot, wide, f3, o->imm);
      break;
    case 0x67:
      if (f3 == 0) o->fn = PICK(jalr);
      break;
    case 0x6f:
      o->imm = (int32_t)(insn & 0x80000000) >> 11 | (int32_t)((insn & 0xff000) | (insn >> 9 & 0x800) | (insn >> 20 & 0x7fe));
      FN(decode_jal)(o, slot, wide, o->imm);
      break;
    case 0x73:
      if (f3 == 0) {
        if (insn == 0x00000073) o->fn = FN(ecall);
        else if (insn == 0x00100073) o->fn = FN(ebreak);
        else if (insn == 0x10200073) o->fn = FN(sret);
        else if (insn == 0x10500073) o->fn = FN(wfi);
        else if (f7 == 9 && rd == 0) o->fn = FN(sfence_vma);
      } else if (f3 != 4) {
        o->imm = (int32_t)(insn >> 20);
        o->aux = (uint8_t)f3;
        o->fn = FN(csr);
      }
      break;
  }
}

static void FN(put_point_before)(cpu_t *c, op_t *o, uint32_t number, uint32_t insn) {
  if (number == NO_POINT) return;
  if (!c->page->behind) c->page->behind = calloc(SLOTS, sizeof *c->page->behind);
  if (!c->page->behind) abort();
  c->page->behind[o - c->page->ops] = (behind_t){o->fn, number, what_it_touches(insn)};
  o->fn = FN(point);
}

// The instruction spans two pages. What follows on the next page depends on the mapping in
// force, so it is checked each time. A point comes after that check: a thread that has to
// fetch the page first has not reached the instruction yet.
H(cross) {
  uint64_t pa, next = c->page_va + PAGE_SIZE;
  uint16_t low, high;
  if (!mmu_translate(c, next, ACC_EXEC, &pa)) GO(trap);
  if (!pa_in_ram(c, pa, 2)) {
    c->trap_cause = CAUSE_FETCH_ACCESS;
    c->trap_value = next;
    GO(trap);
  }
  memcpy(&low, c->page->data + 4094, 2);
  memcpy(&high, c->ram + (pa - RAM_BASE), 2);
  uint32_t insn = (uint32_t)high << 16 | low;
  if (insn != c->page->cross_insn || !c->page->cross_fn) {
    op_t *slot = &c->page->ops[SLOTS - 1];
    FN(decode_insn)(slot, insn, SLOTS - 1, true);
    if (!slot->fn) slot->fn = FN(illegal);
    FN(put_point_before)(c, slot, c->page->cross_point, insn);
    c->page->cross_insn = insn;
    c->page->cross_fn = slot->fn;
    slot->fn = FN(cross);
  }
  MUSTTAIL return c->page->cross_fn(op, c, n);
}

H(decode) {
  uint32_t slot = (uint32_t)(op - c->page->ops), insn = 0, number = c->prv == PRV_U ? machine_user_code(c, slot) : NO_POINT;
  op_t *o = &c->page->ops[slot];
  uint16_t half;
  memcpy(&half, c->page->data + slot * 2, 2);
  if ((half & 3) != 3) {
    insn = expand_compressed(half);
    if (insn) FN(decode_insn)(o, insn, slot, false);
    if (!insn || !o->fn) o->fn = FN(illegal);
  } else if (slot == SLOTS - 1) {
    c->page->cross_point = number;
    c->page->cross_fn = NULL;
    o->fn = FN(cross);
    DISPATCH();
  } else {
    memcpy(&insn, c->page->data + slot * 2, 4);
    FN(decode_insn)(o, insn, slot, true);
    if (!o->fn) o->fn = FN(illegal);
  }
  FN(put_point_before)(c, o, number, insn);
  DISPATCH();
}

void FN(cpu_run)(cpu_t *c, uint64_t budget) {
  if (!budget) return;
  c->end = c->icount + budget;
  c->reenter = false;
  FN(jump)(NULL, c, (int64_t)budget - 1);
}

#undef H
#undef GO
#undef DISPATCH
#undef NEXT
#undef X
#undef PC
#undef RETIRED
#undef BOTH
#undef ALU_RR
#undef ALU_RI
#undef SEXT32
#undef BRANCH
#undef IS_TRACED
#undef ONLY_BYTES
#undef TRACE_ACCESS
#undef TRACE_ACCESS_AT
#undef TRACE_CALL
#undef TRACE_FAULT
#undef LOAD
#undef STORE
#undef NEED_FP
#undef FAST_D
#undef PICK
#undef DEST
