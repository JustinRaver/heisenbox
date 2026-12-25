#include "inflate.h"

#include <string.h>

enum { LONGEST_CODE = 15, LITERALS = 288, DISTANCES = 32, END_OF_BLOCK = 256, NO_SYMBOL = 0xffff };

typedef struct {
  const uint8_t *at, *end;
  uint64_t bits;
  unsigned count;          // of bits
  unsigned beyond;         // zero bytes that were put behind the end of the data
} stream_t;

static void refill(stream_t *s) {
  while (s->count <= 56) {
    if (s->at < s->end) s->bits |= (uint64_t)*s->at++ << s->count;
    else s->beyond++;
    s->count += 8;
  }
}

static bool overrun(const stream_t *s) { return s->beyond * 8 > s->count; }

static uint32_t take(stream_t *s, unsigned count) {
  refill(s);
  uint32_t value = (uint32_t)(s->bits & ((1ull << count) - 1));
  s->bits >>= count;
  s->count -= count;
  return value;
}

// For each possible continuation of the data the symbol that comes next, and the length of its
// code in the lowest four bits. 0 where there is none.
typedef struct {
  uint16_t next[1 << LONGEST_CODE];
} codes_t;

static uint32_t reversed(uint32_t code, unsigned length) {
  uint32_t result = 0;
  while (length--) result = result << 1 | (code & 1), code >>= 1;
  return result;
}

static bool make_codes(codes_t *c, const uint8_t *lengths, unsigned count) {
  uint32_t of_length[LONGEST_CODE + 1] = {0}, first[LONGEST_CODE + 1] = {0};
  for (unsigned i = 0; i < count; i++) of_length[lengths[i]]++;
  of_length[0] = 0;
  for (unsigned length = 1; length <= LONGEST_CODE; length++) {
    first[length] = (first[length - 1] + of_length[length - 1]) << 1;
    if (first[length] + of_length[length] > 1u << length) return false;
  }
  memset(c, 0, sizeof *c);
  for (unsigned i = 0; i < count; i++) {
    unsigned length = lengths[i];
    if (!length) continue;
    for (uint32_t k = reversed(first[length]++, length); k < 1u << LONGEST_CODE; k += 1u << length)
      c->next[k] = (uint16_t)(i << 4 | length);
  }
  return true;
}

static uint32_t symbol(stream_t *s, const codes_t *c) {
  refill(s);
  uint32_t found = c->next[s->bits & ((1u << LONGEST_CODE) - 1)];
  if (!found) return NO_SYMBOL;
  take(s, found & 15);
  return found >> 4;
}

static bool fixed_codes(codes_t *literals, codes_t *distances) {
  uint8_t lengths[LITERALS];
  for (unsigned i = 0; i < LITERALS; i++) lengths[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
  if (!make_codes(literals, lengths, LITERALS)) return false;
  memset(lengths, 5, DISTANCES);
  return make_codes(distances, lengths, DISTANCES);
}

// The lengths of the codes are packed with codes of their own, which use `literals` meanwhile.
static bool read_codes(stream_t *s, codes_t *literals, codes_t *distances) {
  static const uint8_t order[] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
  uint8_t lengths[LITERALS + DISTANCES] = {0};
  unsigned literal_count = 257 + take(s, 5), distance_count = 1 + take(s, 5), length_count = 4 + take(s, 4);
  if (literal_count > LITERALS) return false;
  for (unsigned i = 0; i < length_count; i++) lengths[order[i]] = (uint8_t)take(s, 3);
  if (!make_codes(literals, lengths, sizeof order)) return false;
  memset(lengths, 0, sizeof lengths);
  for (unsigned i = 0, all = literal_count + distance_count; i < all;) {
    uint32_t what = symbol(s, literals);
    if (what < 16) {
      lengths[i++] = (uint8_t)what;
      continue;
    }
    if (what > 18 || (what == 16 && !i)) return false;
    uint8_t value = what == 16 ? lengths[i - 1] : 0;
    unsigned times = what == 16 ? 3 + take(s, 2) : what == 17 ? 3 + take(s, 3) : 11 + take(s, 7);
    if (times > all - i) return false;
    while (times--) lengths[i++] = value;
  }
  return make_codes(literals, lengths, literal_count) && make_codes(distances, lengths + literal_count, distance_count);
}

typedef struct {
  uint8_t *data;
  size_t count, size;
} output_t;

static bool unpack_block(stream_t *s, const codes_t *literals, const codes_t *distances, output_t *out) {
  static const uint16_t length_base[] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                         31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
  static const uint8_t length_bits[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
  static const uint16_t distance_base[] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                           193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
  for (;;) {
    uint32_t what = symbol(s, literals);
    if (what == END_OF_BLOCK) return !overrun(s);
    if (what < END_OF_BLOCK) {
      if (out->count == out->size) return false;
      out->data[out->count++] = (uint8_t)what;
      continue;
    }
    what -= END_OF_BLOCK + 1;
    if (what >= sizeof length_bits) return false;
    size_t length = length_base[what] + take(s, length_bits[what]);
    uint32_t far = symbol(s, distances);
    if (far >= sizeof distance_base / sizeof *distance_base) return false;
    size_t distance = distance_base[far] + take(s, far < 2 ? 0 : far / 2 - 1);
    if (distance > out->count || length > out->size - out->count) return false;
    // The piece may overlap with its own copy.
    for (; length; length--, out->count++) out->data[out->count] = out->data[out->count - distance];
  }
}

static bool copy_block(stream_t *s, output_t *out) {
  take(s, s->count % 8);
  uint32_t length = take(s, 16);
  if ((take(s, 16) ^ 0xffff) != length || length > out->size - out->count) return false;
  while (length--) out->data[out->count++] = (uint8_t)take(s, 8);
  return !overrun(s);
}

// The checksum of the zlib format, Adler-32.
static uint32_t checksum(const uint8_t *data, size_t size) {
  uint32_t a = 1, b = 0;
  while (size) {
    size_t part = size < 5552 ? size : 5552;  // the sums stay below 2 to the 32nd for so long
    size -= part;
    while (part--) b += a += *data++;
    a %= 65521, b %= 65521;
  }
  return b << 16 | a;
}

bool inflate(const uint8_t *in, size_t in_size, uint8_t *out, size_t out_size) {
  static codes_t literals, distances;
  if (in_size < 2 || (in[0] & 15) != 8 || (in[0] << 8 | in[1]) % 31 || in[1] & 0x20) return false;
  stream_t s = {.at = in + 2, .end = in + in_size};
  output_t o = {.data = out, .size = out_size};
  for (bool last = false; !last;) {
    last = take(&s, 1);
    uint32_t kind = take(&s, 2);
    if (kind == 3) return false;
    if (kind == 0) {
      if (!copy_block(&s, &o)) return false;
      continue;
    }
    if (!(kind == 1 ? fixed_codes(&literals, &distances) : read_codes(&s, &literals, &distances))) return false;
    if (!unpack_block(&s, &literals, &distances, &o)) return false;
  }
  take(&s, s.count % 8);
  uint32_t expected = 0;
  for (int i = 0; i < 4; i++) expected = expected << 8 | take(&s, 8);
  return o.count == out_size && !overrun(&s) && expected == checksum(out, out_size);
}
