// Builds the flattened device tree that tells the guest kernel what the machine consists of.
#ifndef HEISENBOX_FDT_H
#define HEISENBOX_FDT_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
  uint64_t ram_base, ram_size;
  const char *cmdline;
  uint64_t initrd_start, initrd_end;
  const uint8_t *seed;
  size_t seed_len;
} fdt_info_t;

size_t fdt_build(uint8_t *out, size_t cap, const fdt_info_t *info);

#endif
