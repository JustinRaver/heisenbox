// Environment for the official riscv-tests: the test runs in user mode on the bare machine,
// with paging off, and reports through the box's own call instead of a memory mailbox.
#ifndef HEISENBOX_RISCV_TEST_H
#define HEISENBOX_RISCV_TEST_H

#define TESTNUM gp
#define RVTEST_RV64U .macro init; .endm
#define RVTEST_RV64UF .macro init; csrwi fcsr, 0; .endm
#define RVTEST_RV64S .macro init; .endm

#define EXIT_CODE_BEGIN(n) li a0, n; .insn i 0x0b, 0, a0, a0, 4;

#define RVTEST_CODE_BEGIN  \
  .section .text.init;     \
  .globl _start;           \
  _start:                  \
  la t0, trap;             \
  csrw stvec, t0;          \
  li t0, (1 << 13);        \
  csrs sstatus, t0;        \
  li t0, (1 << 8);         \
  csrc sstatus, t0;        \
  la t0, 1f;               \
  csrw sepc, t0;           \
  sret;                    \
  .align 2;                \
  trap: li a0, 1000;       \
  csrr a1, scause;         \
  add a0, a0, a1;          \
  .insn i 0x0b, 0, a0, a0, 4; \
  1: init

#define RVTEST_CODE_END
#define RVTEST_PASS EXIT_CODE_BEGIN(0)
#define RVTEST_FAIL mv a0, TESTNUM; .insn i 0x0b, 0, a0, a0, 4;
#define EXTRA_DATA
#define RVTEST_DATA_BEGIN .align 4; .global begin_signature; begin_signature:
#define RVTEST_DATA_END .align 4; .global end_signature; end_signature:

#endif
