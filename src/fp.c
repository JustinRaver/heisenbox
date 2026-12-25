// Floating point (the F and D extensions).
//
// Ordinary results come from the host: IEEE 754 fixes them to the last bit, and the host's
// rounding mode always follows the guest's. Everything on which ARM and x86 may disagree
// (not a number, tiny results, the fifth rounding mode) goes to the integer routines.
#include "fp.h"

#include <fenv.h>
#include <float.h>
#include <math.h>

#include "softfp.h"

#define BOX 0xffffffff00000000ull

#ifndef __wasm__

void fp_set_rounding(cpu_t *c, uint32_t frm) {
  static const int host[8] = {FE_TONEAREST, FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD,
                              FE_TONEAREST, FE_TONEAREST,  FE_TONEAREST, FE_TONEAREST};
  c->frm = frm & 7;
  c->fp_ready = c->fs == 3 && c->frm < RMM;
  fesetround(host[c->frm]);
}

// Ordinary operations leave their flags with the host until somebody asks.
uint32_t fp_read_flags(cpu_t *c) {
  int h = fetestexcept(FE_INEXACT | FE_OVERFLOW | FE_DIVBYZERO | FE_INVALID);
  c->fflags |= (h & FE_INEXACT ? FP_NX : 0) | (h & FE_OVERFLOW ? FP_OF : 0) |
               (h & FE_DIVBYZERO ? FP_DZ : 0) | (h & FE_INVALID ? FP_NV : 0);
  return c->fflags;
}

void fp_write_flags(cpu_t *c, uint32_t flags) {
  feclearexcept(FE_ALL_EXCEPT);
  c->fflags = flags & 31;
}

#else  // the integer routines do everything

void fp_set_rounding(cpu_t *c, uint32_t frm) { c->frm = frm & 7; }
uint32_t fp_read_flags(cpu_t *c) { return c->fflags; }
void fp_write_flags(cpu_t *c, uint32_t flags) { c->fflags = flags & 31; }

#endif

static uint64_t unbox(uint64_t bits) { return (bits & BOX) == BOX ? bits & ~BOX : NAN_SINGLE; }

static float as_float(uint64_t bits) {
  uint32_t s = (uint32_t)bits;
  float f;
  memcpy(&f, &s, 4);
  return f;
}

static uint64_t float_bits(float f) {
  uint32_t s;
  memcpy(&s, &f, 4);
  return s;
}

static bool ordinary_d(double r) { return fabs(r) > DBL_MIN; }
static bool ordinary_s(float r) { return fabsf(r) > FLT_MIN; }

static bool is_nan(bool wide, uint64_t v) {
  return wide ? (v << 1) > 0xffe0000000000000ull : (uint32_t)(v << 1) > 0xff000000u;
}
static bool is_signaling(bool wide, uint64_t v) { return is_nan(wide, v) && !(v >> (wide ? 51 : 22) & 1); }

enum { ADD, SUB, MUL, DIV, SQRT = 11 };

static bool host_can_do(const cpu_t *c, uint32_t rm) { return HOST_HAS_FLAGS && rm == c->frm && rm < RMM; }

static uint64_t arithmetic(cpu_t *c, bool wide, uint32_t what, uint64_t a, uint64_t b, uint32_t rm) {
  if (host_can_do(c, rm)) {
    if (wide) {
      double x = as_double(a), y = as_double(b);
      double r = what == ADD ? x + y : what == SUB ? x - y : what == MUL ? x * y : what == DIV ? x / y : sqrt(x);
      if (ordinary_d(r)) return as_bits(r);
    } else {
      float x = as_float(a), y = as_float(b);
      float r = what == ADD ? x + y : what == SUB ? x - y : what == MUL ? x * y : what == DIV ? x / y : sqrtf(x);
      if (ordinary_s(r)) return float_bits(r);
    }
  }
  fp_format_t f = wide ? FP_DOUBLE : FP_SINGLE;
  uint64_t sign = wide ? 1ull << 63 : 1ull << 31;
  switch (what) {
    case ADD: return soft_add(f, a, b, rm, &c->fflags);
    case SUB: return soft_add(f, a, is_nan(wide, b) ? b : b ^ sign, rm, &c->fflags);
    case MUL: return soft_mul(f, a, b, rm, &c->fflags);
    case DIV: return soft_div(f, a, b, rm, &c->fflags);
    default: return soft_sqrt(f, a, rm, &c->fflags);
  }
}

static uint64_t fused(cpu_t *c, bool wide, uint32_t insn, uint64_t a, uint64_t b, uint64_t d, uint32_t rm) {
  uint64_t sign = wide ? 1ull << 63 : 1ull << 31;
  if (insn & 8 && !is_nan(wide, a)) a ^= sign;  // FNMSUB and FNMADD
  if (insn & 4 && !is_nan(wide, d)) d ^= sign;  // FMSUB and FNMADD
  if (host_can_do(c, rm)) {
    if (wide) {
      double r = fma(as_double(a), as_double(b), as_double(d));
      if (ordinary_d(r)) return as_bits(r);
    } else {
      float r = fmaf(as_float(a), as_float(b), as_float(d));
      if (ordinary_s(r)) return float_bits(r);
    }
  }
  return soft_fma(wide ? FP_DOUBLE : FP_SINGLE, a, b, d, rm, &c->fflags);
}

static uint64_t pick(cpu_t *c, bool wide, uint64_t a, uint64_t b, bool want_max) {
  if (is_signaling(wide, a) || is_signaling(wide, b)) c->fflags |= FP_NV;
  if (is_nan(wide, a)) return is_nan(wide, b) ? (wide ? NAN_DOUBLE : NAN_SINGLE) : b;
  if (is_nan(wide, b)) return a;
  double x = wide ? as_double(a) : (double)as_float(a), y = wide ? as_double(b) : (double)as_float(b);
  if (x == y) return want_max ? a & b : a | b;  // decides between +0 and -0
  return (x < y) != want_max ? a : b;
}

static uint64_t compare(cpu_t *c, bool wide, uint64_t a, uint64_t b, uint32_t f3) {
  if (is_nan(wide, a) || is_nan(wide, b)) {
    if (f3 != 2 || is_signaling(wide, a) || is_signaling(wide, b)) c->fflags |= FP_NV;
    return 0;
  }
  double x = wide ? as_double(a) : (double)as_float(a), y = wide ? as_double(b) : (double)as_float(b);
  return f3 == 2 ? x == y : f3 == 1 ? x < y : x <= y;
}

static uint64_t sign_inject(bool wide, uint64_t a, uint64_t b, uint32_t f3) {
  uint64_t sign = wide ? 1ull << 63 : 1ull << 31;
  return (a & ~sign) | ((f3 == 0 ? b : f3 == 1 ? ~b : a ^ b) & sign);
}

static uint64_t classify(bool wide, uint64_t v) {
  int fraction_bits = wide ? 52 : 23, most = wide ? 2047 : 255;
  uint64_t fraction = v & ((1ull << fraction_bits) - 1);
  int exponent = (int)(v >> fraction_bits) & most;
  bool negative = v >> (wide ? 63 : 31) & 1;
  if (exponent == most) return fraction ? (is_signaling(wide, v) ? 1u << 8 : 1u << 9) : negative ? 1u << 0 : 1u << 7;
  if (exponent) return negative ? 1u << 1 : 1u << 6;
  if (fraction) return negative ? 1u << 2 : 1u << 5;
  return negative ? 1u << 3 : 1u << 4;
}

static uint64_t from_int(cpu_t *c, bool wide, uint64_t v, uint32_t kind, uint32_t rm) {
  if (kind == 0) v = (uint64_t)(int64_t)(int32_t)v;
  if (kind == 1) v = (uint32_t)v;
  if (wide && kind < 2) return as_bits(kind ? (double)(uint32_t)v : (double)(int32_t)v);  // always exact
  bool negative = !(kind & 1) && (int64_t)v < 0;
  return soft_from_int(wide ? FP_DOUBLE : FP_SINGLE, negative, negative ? 0 - v : v, rm, &c->fflags);
}

static uint64_t to_int(cpu_t *c, bool wide, uint64_t a, uint32_t kind, uint32_t rm) {
  uint64_t v = soft_to_int(wide ? FP_DOUBLE : FP_SINGLE, a, kind < 2 ? 32 : 64, !(kind & 1), rm, &c->fflags);
  return kind < 2 ? (uint64_t)(int64_t)(int32_t)v : v;
}

static bool rounds(uint32_t what) { return what < 4 || what == 8 || what == 11 || what == 24 || what == 26; }

bool fp_execute(cpu_t *c, uint32_t insn) {
  uint32_t rd = insn >> 7 & 31, rs1 = insn >> 15 & 31, rs2 = insn >> 20 & 31;
  uint32_t f3 = insn >> 12 & 7, format = insn >> 25 & 3, what = insn >> 27;
  uint32_t rm = f3 == RDYN ? c->frm : f3;
  if (format > 1) return false;
  bool wide = format == 1, three = (insn & 0x7f) != 0x53;
  if ((three || rounds(what)) && rm > RMM) return false;
  uint64_t a = wide ? c->f[rs1] : unbox(c->f[rs1]), b = wide ? c->f[rs2] : unbox(c->f[rs2]);
  uint64_t boxed = wide ? 0 : BOX, whole = 0;
  bool to_x = false;
  if (three) {
    uint64_t d = wide ? c->f[what] : unbox(c->f[what]);
    c->f[rd] = boxed | fused(c, wide, insn, a, b, d, rm);
    return true;
  }
  switch (what) {
    case ADD: case SUB: case MUL: case DIV: c->f[rd] = boxed | arithmetic(c, wide, what, a, b, rm); break;
    case SQRT:
      if (rs2) return false;
      c->f[rd] = boxed | arithmetic(c, wide, SQRT, a, 0, rm);
      break;
    case 4:
      if (f3 > 2) return false;
      c->f[rd] = boxed | sign_inject(wide, a, b, f3);
      break;
    case 5:
      if (f3 > 1) return false;
      c->f[rd] = boxed | pick(c, wide, a, b, f3);
      break;
    case 8:
      if (rs2 != (wide ? 0 : 1)) return false;
      if (wide) c->f[rd] = soft_convert(FP_SINGLE, FP_DOUBLE, unbox(c->f[rs1]), rm, &c->fflags);
      else c->f[rd] = BOX | soft_convert(FP_DOUBLE, FP_SINGLE, c->f[rs1], rm, &c->fflags);
      break;
    case 20:
      if (f3 > 2) return false;
      whole = compare(c, wide, a, b, f3);
      to_x = true;
      break;
    case 24:
      if (rs2 > 3) return false;
      whole = to_int(c, wide, a, rs2, rm);
      to_x = true;
      break;
    case 26:
      if (rs2 > 3) return false;
      c->f[rd] = boxed | from_int(c, wide, c->x[rs1], rs2, rm);
      break;
    case 28:
      if (rs2 || f3 > 1) return false;
      whole = f3 ? classify(wide, a) : wide ? c->f[rs1] : (uint64_t)(int64_t)(int32_t)c->f[rs1];
      to_x = true;
      break;
    case 30:
      if (rs2 || f3) return false;
      c->f[rd] = wide ? c->x[rs1] : BOX | (uint32_t)c->x[rs1];
      break;
    default: return false;
  }
  if (to_x && rd) c->x[rd] = whole;
  return true;
}
