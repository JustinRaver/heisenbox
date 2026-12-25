// Unpacks the zlib format (RFC 1950 and 1951), in which compilers can store debug information.
#ifndef HEISENBOX_INFLATE_H
#define HEISENBOX_INFLATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The size of the result has to be known. False if the data is damaged or has another size.
bool inflate(const uint8_t *in, size_t in_size, uint8_t *out, size_t out_size);

#endif
