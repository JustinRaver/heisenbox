#ifndef HEISENBOX_FP_H
#define HEISENBOX_FP_H

#include <string.h>

#include "cpu.h"

static inline double as_double(uint64_t bits) {
  double d;
  memcpy(&d, &bits, 8);
  return d;
}

static inline uint64_t as_bits(double d) {
  uint64_t bits;
  memcpy(&bits, &d, 8);
  return bits;
}

// Executes one instruction of the F or D extension that is neither a load nor a store.
// Returns false if it does not exist.
bool fp_execute(cpu_t *c, uint32_t insn);

void fp_set_rounding(cpu_t *c, uint32_t frm);
uint32_t fp_read_flags(cpu_t *c);
void fp_write_flags(cpu_t *c, uint32_t flags);

#endif
