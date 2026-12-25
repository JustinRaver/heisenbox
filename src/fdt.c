#include "fdt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  uint8_t tree[8192], names[1024];
  size_t tree_len, names_len;
} builder_t;

static void put32(uint8_t *p, uint32_t v) {
  for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (24 - 8 * i));
}

static void word(builder_t *b, uint32_t v) {
  put32(b->tree + b->tree_len, v);
  b->tree_len += 4;
}

static void raw(builder_t *b, const void *data, size_t len) {
  if (b->tree_len + len + 8 > sizeof b->tree) abort();
  memcpy(b->tree + b->tree_len, data, len);
  b->tree_len += len;
  while (b->tree_len % 4) b->tree[b->tree_len++] = 0;
}

static uint32_t name_offset(builder_t *b, const char *name) {
  size_t len = strlen(name) + 1;
  for (size_t at = 0; at < b->names_len; at += strlen((char *)b->names + at) + 1)
    if (!strcmp((char *)b->names + at, name)) return (uint32_t)at;
  if (b->names_len + len > sizeof b->names) abort();
  memcpy(b->names + b->names_len, name, len);
  b->names_len += len;
  return (uint32_t)(b->names_len - len);
}

static void open_node(builder_t *b, const char *name) {
  word(b, 1);
  raw(b, name, strlen(name) + 1);
}
static void close_node(builder_t *b) { word(b, 2); }

static void prop(builder_t *b, const char *name, const void *data, size_t len) {
  word(b, 3);
  word(b, (uint32_t)len);
  word(b, name_offset(b, name));
  raw(b, data, len);
}
static void prop_text(builder_t *b, const char *name, const char *text) { prop(b, name, text, strlen(text) + 1); }

static void prop_cells(builder_t *b, const char *name, int count, const uint32_t *cells) {
  uint8_t data[64];
  for (int i = 0; i < count; i++) put32(data + 4 * i, cells[i]);
  prop(b, name, data, (size_t)count * 4);
}
#define CELLS(b, name, ...) \
  prop_cells(b, name, sizeof((uint32_t[]){__VA_ARGS__}) / 4, (const uint32_t[]){__VA_ARGS__})
#define PAIR(v) (uint32_t)((uint64_t)(v) >> 32), (uint32_t)(v)

static void cpu_nodes(builder_t *b) {
  static const char extensions[] = "i\0m\0a\0f\0d\0c\0zicntr\0zicsr\0zifencei";
  open_node(b, "cpus");
  CELLS(b, "#address-cells", 1);
  CELLS(b, "#size-cells", 0);
  CELLS(b, "timebase-frequency", 1000000000);  // one instruction takes one nanosecond
  open_node(b, "cpu@0");
  prop_text(b, "device_type", "cpu");
  CELLS(b, "reg", 0);
  prop_text(b, "status", "okay");
  prop_text(b, "compatible", "riscv");
  prop_text(b, "riscv,isa", "rv64imafdc_zicntr_zicsr_zifencei");
  prop_text(b, "riscv,isa-base", "rv64i");
  prop(b, "riscv,isa-extensions", extensions, sizeof extensions);
  prop_text(b, "mmu-type", "riscv,sv39");
  open_node(b, "interrupt-controller");
  CELLS(b, "#interrupt-cells", 1);
  prop(b, "interrupt-controller", "", 0);
  prop_text(b, "compatible", "riscv,cpu-intc");
  close_node(b);
  close_node(b);
  close_node(b);
}

size_t fdt_build(uint8_t *out, size_t cap, const fdt_info_t *info) {
  builder_t *b = calloc(1, sizeof *b);
  if (!b) abort();
  open_node(b, "");
  CELLS(b, "#address-cells", 2);
  CELLS(b, "#size-cells", 2);
  prop_text(b, "compatible", "heisenbox");
  prop_text(b, "model", "heisenbox");
  open_node(b, "chosen");
  prop_text(b, "bootargs", info->cmdline);
  if (info->initrd_end) {
    CELLS(b, "linux,initrd-start", PAIR(info->initrd_start));
    CELLS(b, "linux,initrd-end", PAIR(info->initrd_end));
  }
  prop(b, "rng-seed", info->seed, info->seed_len);
  close_node(b);
  open_node(b, "memory@80000000");
  prop_text(b, "device_type", "memory");
  CELLS(b, "reg", PAIR(info->ram_base), PAIR(info->ram_size));
  close_node(b);
  cpu_nodes(b);
  close_node(b);
  word(b, 9);

  enum { HEADER = 40, RESERVED = 16 };
  size_t names_at = HEADER + RESERVED + b->tree_len, total = names_at + b->names_len;
  if (total > cap) abort();
  memset(out, 0, HEADER + RESERVED);
  const uint32_t header[10] = {0xd00dfeed, (uint32_t)total, HEADER + RESERVED, (uint32_t)names_at, HEADER, 17, 16, 0,
                               (uint32_t)b->names_len, (uint32_t)b->tree_len};
  for (int i = 0; i < 10; i++) put32(out + 4 * i, header[i]);
  memcpy(out + HEADER + RESERVED, b->tree, b->tree_len);
  memcpy(out + names_at, b->names, b->names_len);
  free(b);
  return total;
}
