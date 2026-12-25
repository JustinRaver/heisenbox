// Environment for the official riscv-tests: the test runs in user mode on the bare machine,
// with paging off, and reports its result with the call that ends a run of the box.
#ifndef HEISENBOX_RISCV_TEST_H
#define HEISENBOX_RISCV_TEST_H

#define TESTNUM gp
#define RVTEST_RV64U .macro init; .endm
#define RVTEST_RV64UF .macro init; csrwi fcsr, 0; .endm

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
  trap: csrr a1, scause;   \
  li a2, 8;                \
  beq a1, a2, 2f;          \
  li a0, 1000;             \
  add a0, a0, a1;          \
  2: li a7, 0x09484258;    \
  li a6, 5;                \
  ecall;                   \
  1: init

#define RVTEST_CODE_END
#define RVTEST_PASS li a0, 0; ecall;
#define RVTEST_FAIL mv a0, TESTNUM; ecall;
#define EXTRA_DATA
#define RVTEST_DATA_BEGIN .align 4; .global begin_signature; begin_signature:
#define RVTEST_DATA_END .align 4; .global end_signature; end_signature:

#endif
