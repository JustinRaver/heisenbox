#include "softfp.h"

typedef unsigned __int128 u128;

const fp_format_t FP_SINGLE = {24, 127}, FP_DOUBLE = {53, 1023};

enum kind { ZERO, FINITE, INFINITE, QUIET_NAN, SIGNALING_NAN };

// A finite number is sig * 2^exp, with the top bit of sig always at precision - 1.
typedef struct {
  enum kind kind;
  bool negative;
  int exp;
  uint64_t sig;
} number_t;

static int fraction_bits(fp_format_t f) { return f.precision - 1; }
static uint64_t sign_bit(fp_format_t f) { return f.precision == 53 ? 1ull << 63 : 1ull << 31; }
static uint64_t infinity(fp_format_t f) { return (uint64_t)(2 * f.bias + 1) << fraction_bits(f); }
static uint64_t not_a_number(fp_format_t f) { return f.precision == 53 ? NAN_DOUBLE : NAN_SINGLE; }

static int bit_length(u128 v) {
  uint64_t high = (uint64_t)(v >> 64), low = (uint64_t)v;
  return high ? 128 - __builtin_clzll(high) : low ? 64 - __builtin_clzll(low) : 0;
}

static number_t unpack(fp_format_t f, uint64_t bits) {
  uint64_t fraction = bits & ((1ull << fraction_bits(f)) - 1);
  int exponent = (int)(bits >> fraction_bits(f)) & (2 * f.bias + 1);
  number_t n = {.negative = (bits & sign_bit(f)) != 0};
  if (exponent == 2 * f.bias + 1) {
    n.kind = !fraction ? INFINITE : fraction >> (fraction_bits(f) - 1) ? QUIET_NAN : SIGNALING_NAN;
  } else if (exponent) {
    n.kind = FINITE;
    n.sig = fraction | 1ull << fraction_bits(f);
    n.exp = exponent - f.bias - fraction_bits(f);
  } else if (fraction) {
    int shift = f.precision - bit_length(fraction);
    n.kind = FINITE;
    n.sig = fraction << shift;
    n.exp = 1 - f.bias - fraction_bits(f) - shift;
  }
  return n;
}

static bool is_nan(number_t n) { return n.kind >= QUIET_NAN; }

// Drops the low `shift` bits of sig and rounds. Reports whether anything was lost.
static u128 round_off(u128 sig, int shift, bool negative, uint32_t rm, bool *inexact) {
  if (shift <= 0) {
    *inexact = false;
    return sig << -shift;
  }
  u128 kept = shift < 128 ? sig >> shift : 0;
  u128 lost = shift < 128 ? sig & (((u128)1 << shift) - 1) : sig;
  u128 half = shift <= 128 ? (u128)1 << (shift - 1) : 0;
  bool above = shift <= 128 && lost > half, tie = shift <= 128 && lost == half;
  *inexact = lost != 0;
  switch (rm) {
    case RNE: return kept + (above || (tie && (kept & 1)));
    case RMM: return kept + (above || tie);
    case RDN: return kept + (negative && lost);
    case RUP: return kept + (!negative && lost);
    default: return kept;
  }
}

static uint64_t overflow(fp_format_t f, bool negative, uint32_t rm, uint32_t *flags) {
  *flags |= FP_OF | FP_NX;
  bool to_infinity = rm == RNE || rm == RMM || (rm == RDN && negative) || (rm == RUP && !negative);
  return (negative ? sign_bit(f) : 0) | (infinity(f) - !to_infinity);
}

// Rounds sig * 2^exp into the format. If bits were lost before, the lowest bit of sig is set
// ("jammed"), and there are enough bits above it that it can only break ties.
static uint64_t pack(fp_format_t f, bool negative, u128 sig, int exp, uint32_t rm, uint32_t *flags) {
  uint64_t sign = negative ? sign_bit(f) : 0;
  if (!sig) return sign;
  int length = bit_length(sig), top = exp + length - 1, least = 1 - f.bias;
  int unit = (top > least ? top : least) - fraction_bits(f);
  bool inexact;
  uint64_t m = (uint64_t)round_off(sig, unit - exp, negative, rm, &inexact);
  if (inexact) {
    // Tiny means: still below the smallest normal number when rounded without a lower limit.
    bool tiny = top < least, ignored;
    if (top == least - 1) tiny = !(round_off(sig, length - f.precision, negative, rm, &ignored) >> f.precision);
    *flags |= FP_NX | (tiny ? FP_UF : 0);
  }
  if (m >> f.precision) {
    m >>= 1;
    unit++;
  }
  if (!(m >> fraction_bits(f))) return sign | m;
  int biased = unit + fraction_bits(f) + f.bias;
  if (biased > 2 * f.bias) return overflow(f, negative, rm, flags);
  return sign | (uint64_t)biased << fraction_bits(f) | (m & ((1ull << fraction_bits(f)) - 1));
}

static uint64_t nan_result(fp_format_t f, bool invalid, uint32_t *flags) {
  if (invalid) *flags |= FP_NV;
  return not_a_number(f);
}

static u128 shift_right_jam(u128 v, int shift) {
  if (shift <= 0) return v;
  if (shift >= 128) return v != 0;
  return v >> shift | ((v & (((u128)1 << shift) - 1)) != 0);
}

// Adds two exact products or numbers. `room` is how far x may be shifted to the left.
static uint64_t sum(fp_format_t f, bool x_negative, u128 x, int x_exp, bool y_negative, u128 y, int y_exp,
                    uint32_t rm, uint32_t *flags) {
  if (x_exp < y_exp) {
    bool n = x_negative; x_negative = y_negative; y_negative = n;
    u128 v = x; x = y; y = v;
    int e = x_exp; x_exp = y_exp; y_exp = e;
  }
  int room = 126 - bit_length(x), distance = x_exp - y_exp;
  int left = distance < room ? distance : room;
  x <<= left;
  y = shift_right_jam(y, distance - left);
  int exp = x_exp - left;
  if (x_negative == y_negative) return pack(f, x_negative, x + y, exp, rm, flags);
  if (x == y) return rm == RDN ? sign_bit(f) : 0;
  return x > y ? pack(f, x_negative, x - y, exp, rm, flags) : pack(f, y_negative, y - x, exp, rm, flags);
}

uint64_t soft_add(fp_format_t f, uint64_t a, uint64_t b, uint32_t rm, uint32_t *flags) {
  number_t x = unpack(f, a), y = unpack(f, b);
  if (is_nan(x) || is_nan(y)) return nan_result(f, x.kind == SIGNALING_NAN || y.kind == SIGNALING_NAN, flags);
  if (x.kind == INFINITE && y.kind == INFINITE && x.negative != y.negative) return nan_result(f, true, flags);
  if (x.kind == INFINITE) return a;
  if (y.kind == INFINITE) return b;
  if (x.kind == ZERO && y.kind == ZERO) return x.negative == y.negative ? a : rm == RDN ? sign_bit(f) : 0;
  if (x.kind == ZERO) return b;
  if (y.kind == ZERO) return a;
  return sum(f, x.negative, x.sig, x.exp, y.negative, y.sig, y.exp, rm, flags);
}

uint64_t soft_mul(fp_format_t f, uint64_t a, uint64_t b, uint32_t rm, uint32_t *flags) {
  number_t x = unpack(f, a), y = unpack(f, b);
  uint64_t sign = x.negative != y.negative ? sign_bit(f) : 0;
  if (is_nan(x) || is_nan(y)) return nan_result(f, x.kind == SIGNALING_NAN || y.kind == SIGNALING_NAN, flags);
  if (x.kind == INFINITE || y.kind == INFINITE)
    return x.kind == ZERO || y.kind == ZERO ? nan_result(f, true, flags) : sign | infinity(f);
  if (x.kind == ZERO || y.kind == ZERO) return sign;
  return pack(f, sign != 0, (u128)x.sig * y.sig, x.exp + y.exp, rm, flags);
}

uint64_t soft_div(fp_format_t f, uint64_t a, uint64_t b, uint32_t rm, uint32_t *flags) {
  number_t x = unpack(f, a), y = unpack(f, b);
  uint64_t sign = x.negative != y.negative ? sign_bit(f) : 0;
  if (is_nan(x) || is_nan(y)) return nan_result(f, x.kind == SIGNALING_NAN || y.kind == SIGNALING_NAN, flags);
  if (x.kind == y.kind && x.kind != FINITE) return nan_result(f, true, flags);  // 0/0, inf/inf
  if (x.kind == INFINITE) return sign | infinity(f);
  if (y.kind == INFINITE || x.kind == ZERO) return sign;
  if (y.kind == ZERO) {
    *flags |= FP_DZ;
    return sign | infinity(f);
  }
  u128 numerator = (u128)x.sig << 74;
  u128 quotient = numerator / y.sig;
  if (quotient * y.sig != numerator) quotient |= 1;
  return pack(f, sign != 0, quotient, x.exp - 74 - y.exp, rm, flags);
}

uint64_t soft_sqrt(fp_format_t f, uint64_t a, uint32_t rm, uint32_t *flags) {
  number_t x = unpack(f, a);
  if (is_nan(x)) return nan_result(f, x.kind == SIGNALING_NAN, flags);
  if (x.kind == ZERO) return a;
  if (x.negative) return nan_result(f, true, flags);
  if (x.kind == INFINITE) return a;
  int shift = 126 - f.precision;
  if ((x.exp - shift) & 1) shift--;
  u128 square = (u128)x.sig << shift, rest = square, root = 0;
  for (u128 bit = (u128)1 << 126; bit; bit >>= 2) {
    if (rest >= root + bit) {
      rest -= root + bit;
      root = (root >> 1) + bit;
    } else {
      root >>= 1;
    }
  }
  return pack(f, false, root << 1 | (rest != 0), (x.exp - shift) / 2 - 1, rm, flags);
}

uint64_t soft_fma(fp_format_t f, uint64_t a, uint64_t b, uint64_t c, uint32_t rm, uint32_t *flags) {
  number_t x = unpack(f, a), y = unpack(f, b), z = unpack(f, c);
  bool invalid_product = (x.kind == INFINITE && y.kind == ZERO) || (x.kind == ZERO && y.kind == INFINITE);
  bool signaling = x.kind == SIGNALING_NAN || y.kind == SIGNALING_NAN || z.kind == SIGNALING_NAN;
  if (is_nan(x) || is_nan(y) || is_nan(z) || invalid_product)
    return nan_result(f, signaling || invalid_product, flags);
  bool negative = x.negative != y.negative;
  if (x.kind == INFINITE || y.kind == INFINITE) {
    if (z.kind == INFINITE && z.negative != negative) return nan_result(f, true, flags);
    return (negative ? sign_bit(f) : 0) | infinity(f);
  }
  if (z.kind == INFINITE) return c;
  if (x.kind == ZERO || y.kind == ZERO) {
    if (z.kind != ZERO) return c;
    return z.negative == negative ? c : rm == RDN ? sign_bit(f) : 0;
  }
  u128 product = (u128)x.sig * y.sig;
  if (z.kind == ZERO) return pack(f, negative, product, x.exp + y.exp, rm, flags);
  return sum(f, negative, product, x.exp + y.exp, z.negative, z.sig, z.exp, rm, flags);
}

uint64_t soft_convert(fp_format_t from, fp_format_t to, uint64_t a, uint32_t rm, uint32_t *flags) {
  number_t x = unpack(from, a);
  if (is_nan(x)) return nan_result(to, x.kind == SIGNALING_NAN, flags);
  uint64_t sign = x.negative ? sign_bit(to) : 0;
  if (x.kind == INFINITE) return sign | infinity(to);
  return pack(to, x.negative, x.sig, x.exp, rm, flags);
}

uint64_t soft_from_int(fp_format_t f, bool negative, uint64_t magnitude, uint32_t rm, uint32_t *flags) {
  return pack(f, negative, magnitude, 0, rm, flags);
}

uint64_t soft_to_int(fp_format_t f, uint64_t a, int bits, bool is_signed, uint32_t rm, uint32_t *flags) {
  number_t x = unpack(f, a);
  uint64_t most = (is_signed ? 1ull << (bits - 1) : bits == 64 ? 0 : 1ull << 32) - 1;
  uint64_t least = is_signed ? ~most : 0;
  if (is_nan(x) || x.kind == INFINITE || (x.kind == FINITE && x.exp > 64)) {
    *flags |= FP_NV;
    return x.negative && !is_nan(x) ? least : most;
  }
  bool inexact;
  u128 m = round_off(x.sig, -x.exp, x.negative, rm, &inexact);
  u128 limit = x.negative ? (is_signed ? (u128)most + 1 : 0) : most;
  if (m > limit) {
    *flags |= FP_NV;
    return x.negative ? least : most;
  }
  if (inexact) *flags |= FP_NX;
  return x.negative ? 0 - (uint64_t)m : (uint64_t)m;
}
