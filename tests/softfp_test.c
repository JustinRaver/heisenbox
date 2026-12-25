// Compares the integer arithmetic with the host's, on random numbers of every kind.
#include <fenv.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "softfp.h"

#pragma STDC FENV_ACCESS ON

static uint64_t state = 42;
static uint64_t next(void) {
  uint64_t z = state += 0x9e3779b97f4a7c15ull;
  z = (z ^ z >> 30) * 0xbf58476d1ce4e5b9ull;
  z = (z ^ z >> 27) * 0x94d049bb133111ebull;
  return z ^ z >> 31;
}

// Half of the numbers sit where the trouble is: near 0, 1, the limits, and each other.
static uint64_t number(bool wide, uint64_t near) {
  int fraction = wide ? 52 : 23, most = wide ? 2047 : 255;
  uint64_t exponents[] = {0, 1, 2, (uint64_t)most / 2, (uint64_t)most / 2 + 1, (uint64_t)most - 1, (uint64_t)most};
  uint64_t r = next(), mask = (1ull << fraction) - 1;
  uint64_t part = next() & 1 ? next() & mask : (next() & 1 ? 0 - (next() & 3) : next() & 3) & mask;
  uint64_t exponent = r & 1 ? exponents[(r >> 1) % 7] : (r >> 8) % (uint64_t)(most + 1);
  if (near && r >> 40 & 1) exponent = ((near >> fraction & (uint64_t)most) + (r >> 41 & 3)) % (uint64_t)(most + 1);
  return (r >> 63) << (wide ? 63 : 31) | exponent << fraction | part;
}

static uint32_t host_flags(void) {
  int h = fetestexcept(FE_ALL_EXCEPT);
  return (h & FE_INEXACT ? FP_NX : 0) | (h & FE_OVERFLOW ? FP_OF : 0) | (h & FE_DIVBYZERO ? FP_DZ : 0) |
         (h & FE_INVALID ? FP_NV : 0);
}

static const int modes[4] = {FE_TONEAREST, FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD};
static const char *const names[] = {"add", "mul", "div", "sqrt", "fma", "convert", "to int64", "from int64"};

static uint64_t run_host(int what, bool wide, uint64_t a, uint64_t b, uint64_t c) {
  volatile double x, y, z, r = 0;
  volatile float xs, ys, zs, rs = 0;
  uint32_t as = (uint32_t)a, bs = (uint32_t)b, cs = (uint32_t)c, out;
  uint64_t bits;
  memcpy((void *)&x, &a, 8), memcpy((void *)&y, &b, 8), memcpy((void *)&z, &c, 8);
  memcpy((void *)&xs, &as, 4), memcpy((void *)&ys, &bs, 4), memcpy((void *)&zs, &cs, 4);
  // Only the wanted width is computed: the other one would leave its flags behind.
  if (what == 5) {
    if (wide) rs = (float)x;
    else r = (double)xs;
    wide = !wide;
  } else if (wide) {
    switch (what) {
      case 0: r = x + y; break;
      case 1: r = x * y; break;
      case 2: r = x / y; break;
      case 3: r = sqrt(x); break;
      case 4: r = fma(x, y, z); break;
      default: r = (double)(int64_t)a; break;
    }
  } else {
    switch (what) {
      case 0: rs = xs + ys; break;
      case 1: rs = xs * ys; break;
      case 2: rs = xs / ys; break;
      case 3: rs = sqrtf(xs); break;
      case 4: rs = fmaf(xs, ys, zs); break;
      default: rs = (float)(int64_t)a; break;
    }
  }
  if (wide) {
    memcpy(&bits, (void *)&r, 8);
    return isnan(r) ? NAN_DOUBLE : bits;
  }
  memcpy(&out, (void *)&rs, 4);
  return isnan(rs) ? NAN_SINGLE : out;
}

static uint64_t run_soft(int what, bool wide, uint64_t a, uint64_t b, uint64_t c, uint32_t rm, uint32_t *flags) {
  fp_format_t f = wide ? FP_DOUBLE : FP_SINGLE;
  switch (what) {
    case 0: return soft_add(f, a, b, rm, flags);
    case 1: return soft_mul(f, a, b, rm, flags);
    case 2: return soft_div(f, a, b, rm, flags);
    case 3: return soft_sqrt(f, a, rm, flags);
    case 4: return soft_fma(f, a, b, c, rm, flags);
    case 5: return soft_convert(f, wide ? FP_SINGLE : FP_DOUBLE, a, rm, flags);
    default: return soft_from_int(f, (int64_t)a < 0, (int64_t)a < 0 ? 0 - a : a, rm, flags);
  }
}

int main(void) {
  long checked = 0, wrong = 0;
  for (long i = 0; i < 6000000 && wrong < 10; i++) {
    int what = (int)(next() % 8);
    if (what == 6) continue;
    bool wide = next() & 1;
    uint32_t rm = (uint32_t)(next() % 4), flags = 0;
    uint64_t a = number(wide, 0), b = number(wide, a), c = number(wide, a);
    if (what == 7) a = next() >> next() % 64;
    fesetround(modes[rm]);
    feclearexcept(FE_ALL_EXCEPT);
    uint64_t want = run_host(what, wide, a, b, c);
    uint32_t want_flags = host_flags();
    fesetround(FE_TONEAREST);
    uint64_t got = run_soft(what, wide, a, b, c, rm, &flags);
    // Infinity times zero plus a quiet NaN raises "invalid" on RISC-V and ARM, not on x86.
    bool x86_exception = what == 4 && got == (wide ? NAN_DOUBLE : NAN_SINGLE);
    checked++;
    if (got != want || (!x86_exception && (flags & ~(uint32_t)FP_UF) != want_flags)) {
      printf("%s %s mode %u: %016llx %016llx %016llx gives %016llx/%x, host %016llx/%x\n", names[what],
             wide ? "double" : "single", rm, (unsigned long long)a, (unsigned long long)b, (unsigned long long)c,
             (unsigned long long)got, flags, (unsigned long long)want, want_flags);
      wrong++;
    }
  }
  printf("softfp: %ld operations compared with the host, %ld differ\n", checked, wrong);
  return wrong != 0;
}
