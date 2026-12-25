// IEEE 754 arithmetic done with integers only: every rounding mode, exact flags, and the
// same bits on every host. Used for the cases in which hosts differ or have no answer.
#ifndef HEISENBOX_SOFTFP_H
#define HEISENBOX_SOFTFP_H

#include <stdbool.h>
#include <stdint.h>

enum { FP_NX = 1, FP_UF = 2, FP_OF = 4, FP_DZ = 8, FP_NV = 16 };
enum { RNE, RTZ, RDN, RUP, RMM, RDYN = 7 };

typedef struct {
  int precision;  // bits of the significand, with the hidden one
  int bias;
} fp_format_t;

extern const fp_format_t FP_SINGLE, FP_DOUBLE;

#define NAN_DOUBLE 0x7ff8000000000000ull
#define NAN_SINGLE 0x7fc00000ull

uint64_t soft_add(fp_format_t f, uint64_t a, uint64_t b, uint32_t rm, uint32_t *flags);
uint64_t soft_mul(fp_format_t f, uint64_t a, uint64_t b, uint32_t rm, uint32_t *flags);
uint64_t soft_div(fp_format_t f, uint64_t a, uint64_t b, uint32_t rm, uint32_t *flags);
uint64_t soft_sqrt(fp_format_t f, uint64_t a, uint32_t rm, uint32_t *flags);
uint64_t soft_fma(fp_format_t f, uint64_t a, uint64_t b, uint64_t c, uint32_t rm, uint32_t *flags);
uint64_t soft_convert(fp_format_t from, fp_format_t to, uint64_t a, uint32_t rm, uint32_t *flags);
uint64_t soft_from_int(fp_format_t f, bool negative, uint64_t magnitude, uint32_t rm, uint32_t *flags);

// bits is 32 or 64. Values that do not fit give the nearest one that does.
uint64_t soft_to_int(fp_format_t f, uint64_t a, int bits, bool is_signed, uint32_t rm, uint32_t *flags);

#endif
