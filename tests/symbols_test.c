// Checks src/symbols.c on the programs in tests/data, on ELF files put together here for what compilers do not
// write, and on many damaged copies of both. The argument is the path of tests/data.
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/symbols.h"

static int checks, failures;

#define CHECK(condition, ...)                      \
  do {                                             \
    checks++;                                      \
    if (!(condition)) {                            \
      failures++;                                  \
      printf("%s:%d: ", __FILE__, __LINE__);       \
      printf(__VA_ARGS__);                         \
      printf("\n");                                \
    }                                              \
  } while (0)

typedef struct {
  uint8_t *data;
  size_t size;
} buffer_t;

static bool same(const char *a, const char *b) { return a && b ? !strcmp(a, b) : a == b; }
static const char *shown(const char *s) { return s ? s : "(null)"; }

static void check_place(symbols_t *s, uint64_t address, const char *function, uint64_t offset, const char *file,
                        int line) {
  place_t p;
  bool found = symbols_place(s, address, &p);
  CHECK(found == (function || file) && same(p.function, function) && p.function_offset == offset &&
            same(p.file, file) && p.line == line,
        "at %#" PRIx64 " expected %s+%" PRIu64 " %s:%d, got %s+%" PRIu64 " %s:%d", address, shown(function), offset,
        shown(file), line, shown(p.function), p.function_offset, shown(p.file), p.line);
}

// Without inlined functions, symbols_frames gives what symbols_place gives.
static void check_no_inlines(symbols_t *s, uint64_t from, uint64_t to) {
  for (uint64_t address = from; address < to; address++) {
    place_t place, frame = {0};
    bool known = symbols_place(s, address, &place);
    uint32_t count = symbols_frames(s, address, &frame, 1);
    CHECK(count == known && (!known || (same(frame.function, place.function) && same(frame.file, place.file) &&
                                        frame.line == place.line && frame.function_offset == place.function_offset)),
          "frames and place differ at %#" PRIx64, address);
  }
}

typedef struct {
  const char *function;
  const char *file;
  int line;
} frame_t;

// The function offset belongs to the last frame.
static void check_frames(symbols_t *s, uint64_t address, uint64_t offset, int expected, const frame_t *frames) {
  place_t got[16];
  int count = (int)symbols_frames(s, address, got, 16);
  CHECK(count == expected, "at %#" PRIx64 " expected %d frames, got %d", address, expected, count);
  for (int i = 0; i < count && i < expected; i++)
    CHECK(same(got[i].function, frames[i].function) && same(got[i].file, frames[i].file) &&
              got[i].line == frames[i].line && got[i].function_offset == (i == expected - 1 ? offset : 0),
          "frame %d at %#" PRIx64 " expected %s %s:%d, got %s+%" PRIu64 " %s:%d", i, address, shown(frames[i].function),
          shown(frames[i].file), frames[i].line, shown(got[i].function), got[i].function_offset, shown(got[i].file),
          got[i].line);
  // Fewer places keep the innermost ones.
  for (int most = 0; most < count; most++) {
    place_t few[16] = {0};
    CHECK((int)symbols_frames(s, address, few, (uint32_t)most) == most, "at %#" PRIx64 " most %d", address, most);
    for (int i = 0; i < most; i++)
      CHECK(same(few[i].function, got[i].function) && same(few[i].file, got[i].file) && few[i].line == got[i].line,
            "at %#" PRIx64 " most %d changes frame %d", address, most, i);
    CHECK(!few[most].function && !few[most].file, "at %#" PRIx64 " wrote more than %d", address, most);
  }
}

#define FRAMES(s, address, offset, ...)                                                        \
  check_frames((s), (address), (offset), sizeof((const frame_t[]){__VA_ARGS__}) / sizeof(frame_t), \
               (const frame_t[]){__VA_ARGS__})

static void check_object(symbols_t *s, uint64_t address, const char *name, uint64_t offset, uint64_t size) {
  const char *got = NULL;
  uint64_t got_offset = 0, got_size = 0;
  bool found = symbols_object(s, address, &got, &got_offset, &got_size);
  CHECK(found == !!name && same(got, name) && got_offset == offset && got_size == size,
        "object at %#" PRIx64 " expected %s+%" PRIu64 "/%" PRIu64 ", got %s+%" PRIu64 "/%" PRIu64, address,
        shown(name), offset, size, shown(got), got_offset, got_size);
}

// The name of `size` bytes at an offset in the object with this symbol.
static void check_field(symbols_t *s, const char *symbol, uint64_t offset, uint64_t size, const char *expected) {
  uint64_t address = 0;
  char got[96] = "";
  bool found = symbols_find_object(s, symbol, &address) && symbols_describe(s, address + offset, size, got, sizeof got);
  CHECK(found && same(got, expected), "%" PRIu64 " bytes at %s+%" PRIu64 " expected %s, got %s", size, symbol, offset,
        expected, got);
}

static void check_address(symbols_t *s, uint64_t file_offset, bool found, uint64_t expected) {
  uint64_t address = 0;
  bool got = symbols_address(s, file_offset, &address);
  CHECK(got == found && address == expected, "offset %#" PRIx64 " gave %d %#" PRIx64, file_offset, got, address);
}

static buffer_t load(const char *directory, const char *name) {
  char path[4096];
  snprintf(path, sizeof path, "%s/%s", directory, name);
  FILE *f = fopen(path, "rb");
  if (!f) {
    printf("cannot read %s\n", path);
    exit(1);
  }
  buffer_t b = {malloc(1 << 16), 0};
  if (!b.data) exit(1);
  b.size = fread(b.data, 1, 1 << 16, f);
  fclose(f);
  return b;
}

// ---- the programs in tests/data ----

static void test_shapes(symbols_t *s) {
  check_place(s, 0x1017b, NULL, 0, NULL, 0);
  check_place(s, 0x1017c, "square", 0, "/w/shapes.c", 8);
  check_place(s, 0x10181, "square", 5, "/w/shapes.c", 8);
  check_place(s, 0x10182, "sum_table", 0, "/w/shapes.c", 10);
  check_place(s, 0x1018e, "sum_table", 12, "/w/shapes.c", 11);
  check_place(s, 0x101d3, "sum_table", 0x51, "/w/shapes.c", 15);
  check_place(s, 0x101d4, "_start", 0, "/w/shapes.c", 17);
  check_place(s, 0x101fa, "no_size", 0, "/w/shapes.S", 6);
  check_place(s, 0x101fd, "no_size", 3, "/w/shapes.S", 7);
  check_place(s, 0x101fe, "weak_name", 0, "/w/shapes.S", 13);
  check_place(s, 0x10201, "weak_name", 3, "/w/shapes.S", 14);
  check_place(s, 0x10202, NULL, 0, NULL, 0);
  check_place(s, 0, NULL, 0, NULL, 0);
  check_place(s, UINT64_MAX, NULL, 0, NULL, 0);

  check_object(s, 0x10fff, NULL, 0, 0);
  check_object(s, 0x11000, "counter", 0, 8);
  check_object(s, 0x11007, "counter", 7, 8);
  check_object(s, 0x11008, "table", 0, 256);
  check_object(s, 0x11107, "table", 255, 256);
  check_object(s, 0x11108, NULL, 0, 0);
  check_object(s, 0x10208, "hidden", 0, 24);
  check_object(s, 0x1017c, NULL, 0, 0);

  uint64_t address = 0;
  CHECK(symbols_find_function(s, "sum_table", &address) && address == 0x10182, "sum_table found at %#" PRIx64, address);
  CHECK(symbols_find_object(s, "table", &address) && address == 0x11008, "table found at %#" PRIx64, address);
  CHECK(!symbols_find_function(s, "table", &address) && !symbols_find_object(s, "sum", &address), "found %#" PRIx64, address);

  check_address(s, 0, true, 0x10000);
  check_address(s, 0x17c, true, 0x1017c);
  check_address(s, 0x277, true, 0x10277);
  check_address(s, 0x278, false, 0);
  check_address(s, 0x1000, true, 0x11000);
  check_address(s, 0x1007, true, 0x11007);
  check_address(s, 0x1008, false, 0);
  CHECK(symbols_code_address(s, 0, &address) && address == 0x10000, "code at %#" PRIx64, address);
  CHECK(!symbols_code_address(s, 0x1000, &address), "data is no code");
}

static void test_dwarf4(symbols_t *s) {
  check_place(s, 0x1017b, NULL, 0, NULL, 0);
  // Version 4 does not record the compilation directory in the line table.
  check_place(s, 0x1017c, "fill", 0, "old.c", 9);
  check_place(s, 0x1018c, "fill", 16, "old.c", 10);
  check_place(s, 0x1019b, "fill", 31, "old.c", 12);
  check_place(s, 0x1019c, "_start", 0, "old.c", 14);
  check_place(s, 0x101a7, "_start", 11, "old.c", 16);
  check_place(s, 0x101a8, NULL, 0, NULL, 0);
  check_object(s, 0x1101f, "results", 31, 32);
  check_object(s, 0x11020, NULL, 0, 0);
}

static void test_cpp(symbols_t *s) {
  check_place(s, 0x1017c, "outer::inner::helper", 0, "/w/nested.cpp", 37);
  check_place(s, 0x10182, "outer::inner::Box::Box", 0, "/w/nested.cpp", 16);
  check_place(s, 0x10194, "outer::inner::Box::~Box", 0, "/w/nested.cpp", 21);
  check_place(s, 0x101a4, "outer::inner::Box::get", 0, "/w/nested.cpp", 26);
  check_place(s, 0x101a8, "_start", 0, "/w/nested.cpp", 47);
  check_place(s, 0x101fa, "outer::inner::Holder<...>::twice", 0, "/w/nested.cpp", 32);
  check_place(s, 0x10208, "largest<...>", 8, "/w/nested.cpp", 45);
  check_place(s, 0x1020e, NULL, 0, NULL, 0);
  check_object(s, 0x11002, "outer::inner::Box::live", 2, 4);
}

static void test_pie(symbols_t *s) {
  check_place(s, 0x279, NULL, 0, NULL, 0);
  check_place(s, 0x27a, "largest_value", 0, "/w/pie.c", 6);
  check_place(s, 0x2a7, "largest_value", 45, "/w/pie.c", 9);
  check_place(s, 0x2a8, "_start", 0, "/w/pie.c", 11);
  check_place(s, 0x2bd, "_start", 21, "/w/pie.c", 13);
  check_place(s, 0x2be, NULL, 0, NULL, 0);
  check_object(s, 0x200c, "values", 12, 64);
  check_address(s, 0x27a, true, 0x27a);
  check_address(s, 0xef8, true, 0x1ef8);
  check_address(s, 0xef7, false, 0);
}

static void test_shapes_frames(symbols_t *s) { check_no_inlines(s, 0x10170, 0x10210); }

// inline.c built as DWARF 5 and as DWARF 4, whose line table names the source differently.
static void check_inline(symbols_t *s, const char *c) {
  FRAMES(s, 0x1017c, 0, {"twice", c, 7}, {"entry", c, 18}, {"run", c, 24});
  FRAMES(s, 0x10184, 8, {"entry", c, 16}, {"run", c, 24});
  FRAMES(s, 0x10188, 12, {"twice", c, 6}, {"sum", c, 11}, {"entry", c, 20}, {"run", c, 24});
  FRAMES(s, 0x10194, 24, {"run", c, 25});
  FRAMES(s, 0x10196, 26, {"sum", c, 11}, {"entry", c, 20}, {"run", c, 24});
  // The second copy.
  FRAMES(s, 0x101a8, 44, {"twice", c, 6}, {"sum", c, 11}, {"entry", c, 20}, {"run", c, 25});
  // The parts that were moved to the end.
  FRAMES(s, 0x101b8, 60, {"entry", c, 17}, {"run", c, 24});
  FRAMES(s, 0x101be, 66, {"twice", c, 6}, {"entry", c, 18}, {"run", c, 24});
  FRAMES(s, 0x101ce, 82, {"twice", c, 6}, {"sum", c, 11}, {"entry", c, 20}, {"run", c, 25});
  FRAMES(s, 0x101da, 94, {"run", c, 27});
  FRAMES(s, 0x101de, 0, {"_start", c, 30});
  check_no_inlines(s, 0x101de, 0x10200);
}

static void test_inline5(symbols_t *s) { check_inline(s, "/w/inline.c"); }
static void test_inline4(symbols_t *s) { check_inline(s, "inline.c"); }

static void test_inline_cpp(symbols_t *s) {
  const char *f = "/w/inline.cpp";
  FRAMES(s, 0x1017c, 0, {"shop::serve", f, 20});
  FRAMES(s, 0x10184, 8, {"shop::Till::add", f, 14}, {"shop::serve", f, 20});
  FRAMES(s, 0x1018c, 16, {"shop::larger<...>", f, 8}, {"shop::Till::add", f, 14}, {"shop::serve", f, 20});
  FRAMES(s, 0x101a6, 42, {"shop::larger<...>", f, 8}, {"shop::Till::add", f, 14}, {"shop::serve", f, 21});
  FRAMES(s, 0x101aa, 46, {"shop::Till::add", f, 15}, {"shop::serve", f, 21});
  FRAMES(s, 0x101ae, 0, {"_start", f, 28});
}

// fields.c, built by GCC as DWARF 4 and by clang as DWARF 5.
static void check_fields(symbols_t *s) {
  check_field(s, "plain", 0, 4, "plain");
  check_field(s, "shop", 0, 1, "shop.open");
  check_field(s, "shop", 1, 1, "shop+1");
  check_field(s, "shop", 40, 4, "shop.items[2].id");
  check_field(s, "shop", 48, 8, "shop.items[2].value");
  check_field(s, "shop", 52, 4, "shop.items[2].value+4");
  check_field(s, "shop", 28, 2, "shop.items[1].at.x");
  check_field(s, "shop", 30, 2, "shop.items[1].at.y");
  check_field(s, "shop", 28, 4, "shop.items[1].at");
  check_field(s, "shop", 24, 8, "shop.items[1]");
  check_field(s, "shop", 28, 8, "shop.items[1]+4");
  check_field(s, "shop", 20, 8, "shop.items+12");
  check_field(s, "shop", 62, 2, "shop.corners[1].y");
  check_field(s, "shop", 64, 4, "shop.grid[0][0]");
  check_field(s, "shop", 92, 4, "shop.grid[1][3]");
  check_field(s, "shop", 88, 8, "shop.grid[1]+8");
  check_field(s, "shop", 92, 8, "shop.grid+28");
  check_field(s, "shop", 108, 8, "shop+108");
  check_field(s, "shop", 112, 4, "shop.price");
  check_field(s, "shop", 116, 4, "shop+116");
  check_field(s, "shop", 117, 1, "shop+117");
  check_field(s, "shop", 120, 4, "shop.width");
  check_field(s, "shop", 126, 2, "shop.height");
  check_field(s, "shop", 124, 4, "shop+124");
  check_field(s, "shop", 128, 1, "shop+128");
  check_field(s, "shop", 129, 1, "shop+129");
  check_field(s, "shop", 130, 1, "shop.behind");
  check_field(s, "shop", 128, 4, "shop+128");
  check_field(s, "shop", 132, 4, "shop.visitors");
  check_field(s, "shop", 140, 4, "shop.lock+4");
  check_field(s, "shop", 155, 1, "shop.name[3]");
  check_field(s, "shop", 152, 8, "shop.name");
  check_field(s, "shop", 156, 4, "shop.name+4");
  check_field(s, "shop", 160, 8, "shop.best");
  check_field(s, "shop", 168, 8, "shop.next");
  check_field(s, "shop", 168, 16, "shop+168");
  // What a pointer points to ends with the largest thing that begins there.
  check_field(s, "shop", 0, 0, "shop");
  check_field(s, "shop", 8, 0, "shop.items");
  check_field(s, "shop", 40, 0, "shop.items[2]");
  check_field(s, "shop", 48, 0, "shop.items[2].value");
  check_field(s, "shop", 49, 0, "shop.items[2].value+1");
  check_field(s, "shop", 80, 0, "shop.grid[1]");
  check_field(s, "shop", 116, 0, "shop+116");
  check_field(s, "shop", 124, 0, "shop.depth");
  check_field(s, "shop", 136, 0, "shop.lock");
  check_field(s, "shop", 144, 0, "shop.lock+8");
  check_field(s, "shop", 131, 0, "shop+131");
  check_field(s, "matrix", 40, 4, "matrix[1][2][0]");
  check_field(s, "matrix", 24, 0, "matrix[1]");
  check_field(s, "matrix", 32, 0, "matrix[1][1]");
  check_field(s, "corner", 2, 2, "corner.y");
  check_field(s, "samples", 12, 4, "samples[3]");
  check_field(s, "message", 0, 4, "message.length");
  check_field(s, "message", 5, 1, "message+5");
}

static void test_fields4(symbols_t *s) {
  check_fields(s);
  check_field(s, "sums", 0, 8, "sums.total");
  check_field(s, "sums", 12, 4, "sums.last");
  check_field(s, "counter.0", 0, 4, "counter.0.calls");
  check_field(s, "counter.0", 6, 2, "counter.0.most.y");
}

// Clang has taken two of the structures apart.
static void test_fields5(symbols_t *s) {
  check_fields(s);
  check_field(s, "sums.0", 0, 8, "sums.total");
  check_field(s, "sums.0", 4, 4, "sums.total+4");
  check_field(s, "sums.1", 0, 4, "sums.count");
  check_field(s, "sums.1", 0, 0, "sums.count");
  check_field(s, "add.counter.0", 0, 4, "add.counter.calls");
  check_field(s, "add.counter.2", 0, 2, "add.counter.most.y");
}

static void test_fields_cpp(symbols_t *s) {
  check_field(s, "_ZN4shop3boxE", 0, 8, "shop::box");
  check_field(s, "_ZN4shop3boxE", 8, 4, "shop::box.weight");
  check_field(s, "_ZN4shop3boxE", 12, 1, "shop::box.color");
  check_field(s, "_ZN4shop3boxE", 13, 1, "shop::box.size");
  check_field(s, "_ZN4shop3boxE", 14, 1, "shop::box+14");
  check_field(s, "_ZN4shop3boxE", 12, 2, "shop::box+12");
  check_field(s, "_ZN4shop3boxE", 16, 8, "shop::box.uses");
  check_field(s, "_ZN4shop3boxE", 26, 2, "shop::box.range.last");
  check_field(s, "_ZN4shop3boxE", 8, 0, "shop::box.weight");
  check_field(s, "_ZN4shop5shelfE", 8, 4, "shop::shelf.length");
  check_field(s, "_ZN4shop5shelfE", 24, 4, "shop::shelf+24");  // in a virtual base class
  check_field(s, "_ZN4shop3Box6latestE", 0, 8, "shop::Box::latest");
  check_field(s, "_ZN4shop3Box6pricesE", 8, 4, "shop::Box::prices[2]");
  check_field(s, "_ZN4shop6sharedE", 4, 4, "shop::shared.last");
  check_field(s, "_ZZN4shop5serveEiE4seen", 8, 8, "shop::serve::seen.last");
}

// ---- ELF files put together here ----

typedef struct {
  uint8_t data[1 << 15];
  size_t size;
} writer_t;

static void put(writer_t *w, uint64_t value, unsigned width) {
  for (unsigned i = 0; i < width; i++) w->data[w->size++] = i < 8 ? (uint8_t)(value >> 8 * i) : 0;
}

static void put_bytes(writer_t *w, const void *data, size_t size) {
  memcpy(w->data + w->size, data, size);
  w->size += size;
}

#define BYTES(w, ...) put_bytes((w), (const uint8_t[]){__VA_ARGS__}, sizeof(const uint8_t[]){__VA_ARGS__})
#define STRINGS(w, literal) put_bytes((w), literal, sizeof literal)

static void set(writer_t *w, size_t at, uint64_t value, unsigned width) {
  for (unsigned i = 0; i < width; i++) w->data[at + i] = (uint8_t)(value >> 8 * i);
}

typedef struct {
  const char *name;
  uint64_t address, size;
  uint8_t info;  // binding and type
  uint16_t section;
} symbol_t;

enum { LOCAL_FUNC = 0x02, GLOBAL_FUNC = 0x12, WEAK_FUNC = 0x22, GLOBAL_OBJECT = 0x11, GLOBAL_IFUNC = 0x1a };

typedef struct {
  const symbol_t *symbols;
  size_t symbol_count;
  uint32_t symbol_section_type;  // SHT_SYMTAB or SHT_DYNSYM
  const writer_t *lines, *strings, *line_strings;
  uint64_t debug_flags;
  const struct debug *entries;  // null where there are none
} program_t;

typedef struct debug {
  writer_t lines, strings, line_strings, info, abbrev, string_offsets, addresses, ranges, range_lists;
} debug_t;

// Sections: nothing, .text at 0x1000 of 0x1000 bytes, symbols, their names, the debug sections, the section names.
static void build(writer_t *w, const program_t *p) {
  static writer_t names, symbols;
  names.size = symbols.size = 0;
  put(&names, 0, 1);
  put(&symbols, 0, 24);
  for (size_t i = 0; i < p->symbol_count; i++) {
    const symbol_t *s = &p->symbols[i];
    put(&symbols, names.size, 4);
    put(&symbols, s->info, 1);
    put(&symbols, 0, 1);
    put(&symbols, s->section, 2);
    put(&symbols, s->address, 8);
    put(&symbols, s->size, 8);
    put_bytes(&names, s->name, strlen(s->name) + 1);
  }
  static const char section_names[] =
      "\0.text\0.symtab\0.strtab\0.debug_line\0.debug_str\0.debug_line_str\0.debug_info\0.debug_abbrev\0"
      ".debug_str_offsets\0.debug_addr\0.debug_ranges\0.debug_rnglists\0.shstrtab";
  enum { SECTIONS = 14, TEXT = 1, SYMBOLS, DEBUG = 4, NAMES_OF_SECTIONS = SECTIONS - 1 };
  static const writer_t empty;
  const writer_t *contents[SECTIONS] = {NULL, NULL, &symbols, &names, p->lines, p->strings, p->line_strings};
  const debug_t *d = p->entries;
  if (d) {
    const writer_t *more[] = {&d->info, &d->abbrev, &d->string_offsets, &d->addresses, &d->ranges, &d->range_lists};
    memcpy(&contents[DEBUG + 3], more, sizeof more);
  }
  uint64_t offsets[SECTIONS] = {0}, sizes[SECTIONS] = {0};
  w->size = 0;
  STRINGS(w, "\177ELF\2\1\1");
  while (w->size < 64) put(w, 0, 1);
  for (int i = SYMBOLS; i < NAMES_OF_SECTIONS; i++) {
    const writer_t *content = contents[i] ? contents[i] : &empty;
    offsets[i] = w->size;
    sizes[i] = content->size;
    put_bytes(w, content->data, content->size);
  }
  offsets[NAMES_OF_SECTIONS] = w->size;
  sizes[NAMES_OF_SECTIONS] = sizeof section_names;
  put_bytes(w, section_names, sizeof section_names);
  set(w, 40, w->size, 8);
  set(w, 58, 64, 2);
  set(w, 60, SECTIONS, 2);
  set(w, 62, NAMES_OF_SECTIONS, 2);
  const char *name = section_names;
  for (int i = 0; i < SECTIONS; i++) {
    bool debug = i >= DEBUG && i < NAMES_OF_SECTIONS;
    put(w, (uint64_t)(name - section_names), 4);
    name += strlen(name) + 1;
    put(w, i == SYMBOLS ? p->symbol_section_type : i == 3 || i == NAMES_OF_SECTIONS ? 3 : i ? 1 : 0, 4);
    put(w, i == TEXT ? 6 : debug ? p->debug_flags : 0, 8);
    put(w, i == TEXT ? 0x1000 : 0, 8);
    put(w, offsets[i], 8);
    put(w, i == TEXT ? 0x1000 : sizes[i], 8);
    put(w, i == SYMBOLS ? 3 : 0, 4);
    put(w, 0, 4);
    put(w, 1, 8);
    put(w, i == SYMBOLS ? 24 : 0, 8);
  }
}

// Starts a unit of a line program and returns where its length goes.
static size_t begin_unit(writer_t *w, uint16_t version, size_t *header_length) {
  size_t length = w->size;
  put(w, 0, 4);
  put(w, version, 2);
  if (version >= 5) BYTES(w, 8, 0);
  *header_length = w->size;
  put(w, 0, 4);
  put(w, 2, 1);  // smallest instruction
  if (version >= 4) put(w, 1, 1);
  // is_stmt, line base -3, line range 12, 14 standard opcodes of which the last one is unknown and has 2 operands
  BYTES(w, 1, 0xfd, 12, 14, 0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1, 2);
  return length;
}

static void end_header(writer_t *w, size_t header_length) { set(w, header_length, w->size - header_length - 4, 4); }
static void end_unit(writer_t *w, size_t length) { set(w, length, w->size - length - 4, 4); }

static void set_address(writer_t *w, uint64_t address) {
  BYTES(w, 0, 9, 2);
  put(w, address, 8);
}

#define END_SEQUENCE(w) BYTES(w, 0, 1, 1)
// A row `operations` instructions further and `lines` (-3 to 8) lines further.
#define SPECIAL(w, operations, lines) BYTES(w, (uint8_t)(14 + (operations) * 12 + (lines) + 3))

static void old_unit(writer_t *w, uint16_t version) {
  size_t header, unit = begin_unit(w, version, &header);
  STRINGS(w, "sub");
  STRINGS(w, "/abs");
  put(w, 0, 1);
  STRINGS(w, "main.c");
  BYTES(w, 0, 0, 0);
  STRINGS(w, "one.h");
  BYTES(w, 1, 0, 0);
  STRINGS(w, "two.h");
  BYTES(w, 2, 0, 0);
  STRINGS(w, "/root/three.h");
  BYTES(w, 1, 0, 0);
  put(w, 0, 1);
  end_header(w, header);

  set_address(w, 0x1100);
  SPECIAL(w, 0, 0);           // 0x1100 main.c:1
  BYTES(w, 4, 2, 3, 9, 1);    // file 2, line += 9, copy at the same address: the later row counts
  BYTES(w, 13, 0x81, 1, 5);   // unknown standard opcode
  BYTES(w, 0, 3, 0x80, 1, 2); // unknown extended opcode
  BYTES(w, 2, 2);             // 0x1104
  BYTES(w, 4, 3, 1);          // two.h:10
  BYTES(w, 8);                // const_add_pc: (255 - 14) / 12 = 20 instructions, 0x112c
  BYTES(w, 4, 4, 1);          // three.h:10
  BYTES(w, 9, 3, 0);          // fixed_advance_pc 3, 0x112f
  BYTES(w, 3, 0x76, 1);       // line 0
  SPECIAL(w, 1, 0);           // 0x1131, still line 0
  BYTES(w, 0, 11, 3);         // define_file
  STRINGS(w, "late.h");
  BYTES(w, 1, 0, 0);
  BYTES(w, 4, 5, 3, 20);
  SPECIAL(w, 1, 0);           // 0x1133 late.h:20
  BYTES(w, 4, 99);
  SPECIAL(w, 1, 0);           // 0x1135: a file that does not exist
  BYTES(w, 2, 1);
  END_SEQUENCE(w);            // 0x1137

  set_address(w, 0);          // removed by the linker
  SPECIAL(w, 0, 0);
  BYTES(w, 2, 0x80, 0x40);
  END_SEQUENCE(w);

  set_address(w, 0x1300);     // never ends
  SPECIAL(w, 0, 0);
  end_unit(w, unit);
}

static void new_unit(writer_t *w) {
  size_t header, unit = begin_unit(w, 5, &header);
  BYTES(w, 1, 1, 0x1f, 3);  // directories: line_strp
  put(w, 0, 4);
  put(w, 6, 4);
  put(w, 12, 4);
  BYTES(w, 5, 1, 0x0e, 2, 0x0b, 3, 0x0f, 4, 0x09, 5, 0x1e, 4);  // path strp, data1, udata, block, data16
  const uint32_t paths[] = {0, 4, 8, 4};
  const uint8_t directories[] = {0, 1, 2, 0};
  for (int i = 0; i < 4; i++) {
    put(w, paths[i], 4);
    put(w, directories[i], 1);
    BYTES(w, 0x85, 1, 2, 7, 7);
    put(w, 0, 16);
  }
  end_header(w, header);
  set_address(w, 0x1400);
  BYTES(w, 4, 0);
  SPECIAL(w, 0, 0);  // file 0
  BYTES(w, 4, 1);
  SPECIAL(w, 1, 1);
  BYTES(w, 4, 2);
  SPECIAL(w, 1, 1);
  BYTES(w, 4, 4);
  SPECIAL(w, 1, 1);  // no such file
  BYTES(w, 2, 1);
  END_SEQUENCE(w);
  end_unit(w, unit);
}

static const symbol_t plain_symbols[] = {
    {"$x", 0x1100, 0, LOCAL_FUNC, 1},
    {"$d", 0x1100, 0, 0x00, 1},
    {"$xrv64i2p1", 0x1180, 0, LOCAL_FUNC, 1},
    {"", 0x1190, 4, GLOBAL_FUNC, 1},
    {"local_alias", 0x1100, 0x20, LOCAL_FUNC, 1},
    {"global_alias", 0x1100, 0, GLOBAL_FUNC, 1},
    {"resolver", 0x1200, 0, GLOBAL_IFUNC, 1},
    {"after_resolver", 0x1240, 8, WEAK_FUNC, 1},
    {"c.malloc.malloc", 0x1a00, 16, LOCAL_FUNC, 1},  // this is how zig names its malloc
    {"malloc", 0x1a00, 16, LOCAL_FUNC, 1},
    {"last", 0x1f00, 0, LOCAL_FUNC, 1},
    {"undefined", 0x1800, 16, GLOBAL_FUNC, 0},
    {"outside", 0x1000, 0x100, GLOBAL_OBJECT, 1},
    {"inside", 0x1010, 0x10, GLOBAL_OBJECT, 1},
    {"empty", 0x2000, 0, GLOBAL_OBJECT, 1},
};

static void line_programs(writer_t *lines, writer_t *strings, writer_t *line_strings) {
  lines->size = strings->size = line_strings->size = 0;
  old_unit(lines, 2);
  put(lines, 0xffffffff, 4);  // a 64-bit unit
  put(lines, 6, 8);
  BYTES(lines, 1, 2, 3, 4, 5, 6);
  old_unit(lines, 7);  // an unknown version
  new_unit(lines);
  STRINGS(line_strings, "/comp");
  STRINGS(line_strings, "rel_d");
  STRINGS(line_strings, "/sys");
  STRINGS(strings, "a.c");
  STRINGS(strings, "b.h");
  STRINGS(strings, "c.h");
}

static void test_made_programs(writer_t *elf) {
  static writer_t lines, strings, line_strings;
  line_programs(&lines, &strings, &line_strings);
  program_t program = {plain_symbols, sizeof plain_symbols / sizeof *plain_symbols, 2, &lines, &strings,
                       &line_strings, 0, NULL};
  build(elf, &program);
  symbols_t *s = symbols_open(elf->data, elf->size);
  CHECK(s, "open failed");
  if (!s) return;
  check_place(s, 0x10ff, NULL, 0, NULL, 0);
  check_place(s, 0x1100, "global_alias", 0, "sub/one.h", 10);
  check_place(s, 0x1103, "global_alias", 3, "sub/one.h", 10);
  check_place(s, 0x1104, "global_alias", 4, "/abs/two.h", 10);
  check_place(s, 0x1120, NULL, 0, "/abs/two.h", 10);
  check_place(s, 0x1a04, "malloc", 4, NULL, 0);
  check_place(s, 0x112c, NULL, 0, "/root/three.h", 10);
  check_place(s, 0x112f, NULL, 0, NULL, 0);
  check_place(s, 0x1132, NULL, 0, NULL, 0);
  check_place(s, 0x1133, NULL, 0, "sub/late.h", 20);
  check_place(s, 0x1135, NULL, 0, NULL, 0);
  check_place(s, 0x1137, NULL, 0, NULL, 0);
  check_place(s, 0x1190, NULL, 0, NULL, 0);
  check_place(s, 0x1200, "resolver", 0, NULL, 0);
  check_place(s, 0x123f, "resolver", 0x3f, NULL, 0);
  check_place(s, 0x1240, "after_resolver", 0, NULL, 0);
  check_place(s, 0x1248, NULL, 0, NULL, 0);
  check_place(s, 0x1300, NULL, 0, NULL, 0);
  check_place(s, 0x1400, NULL, 0, "/comp/a.c", 1);
  check_place(s, 0x1402, NULL, 0, "/comp/rel_d/b.h", 2);
  check_place(s, 0x1404, NULL, 0, "/sys/c.h", 3);
  check_place(s, 0x1406, NULL, 0, NULL, 0);
  check_place(s, 0x1800, NULL, 0, NULL, 0);
  check_place(s, 0x1fff, "last", 0xff, NULL, 0);
  check_place(s, 0x2000, NULL, 0, NULL, 0);
  check_place(s, 0, NULL, 0, NULL, 0);
  check_object(s, 0x1012, "inside", 2, 16);
  check_object(s, 0x1020, "outside", 0x20, 0x100);
  check_object(s, 0x2000, NULL, 0, 0);
  check_address(s, 0, false, 0);
  symbols_close(s);

  program.symbol_section_type = 11;  // only .dynsym
  program.debug_flags = 0x800;       // compressed debug sections
  build(elf, &program);
  s = symbols_open(elf->data, elf->size);
  CHECK(s, "open failed");
  if (!s) return;
  check_place(s, 0x1100, "global_alias", 0, NULL, 0);
  check_place(s, 0x1400, NULL, 0, NULL, 0);
  symbols_close(s);
}

// ---- DWARF entries put together here ----

static void put_uleb(writer_t *w, uint64_t value) {
  do {
    put(w, (value & 0x7f) | (value > 0x7f ? 0x80 : 0), 1);
    value >>= 7;
  } while (value);
}

// An entry of the table: its code, tag, whether it has children, and pairs of attribute and form.
static void abbreviation(writer_t *w, unsigned code, unsigned tag, bool children, const unsigned *pairs, size_t count) {
  put_uleb(w, code);
  put_uleb(w, tag);
  put(w, children, 1);
  for (size_t i = 0; i < count; i++) put_uleb(w, pairs[i]);
  put(w, 0, 2);
}

#define ABBREVIATION(w, code, tag, children, ...)                          \
  abbreviation((w), (code), (tag), (children), (const unsigned[]){__VA_ARGS__}, \
               sizeof((const unsigned[]){__VA_ARGS__}) / sizeof(unsigned))

// A version 5 line program in the 64-bit format: 0x1500 is line 5 of /comp/long.c.
static void long_unit(writer_t *w) {
  put(w, 0xffffffff, 4);
  size_t length = w->size;
  put(w, 0, 8);
  put(w, 5, 2);
  BYTES(w, 8, 0);
  size_t header = w->size;
  put(w, 0, 8);
  BYTES(w, 2, 1, 1, 0xfd, 12, 13, 0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1);
  BYTES(w, 1, 1, 0x08, 1);  // one directory, a string
  STRINGS(w, "/comp");
  BYTES(w, 2, 1, 0x1f, 2, 0x0b, 1);  // one file: line_strp, data1
  put(w, 17, 8);
  put(w, 0, 1);
  set(w, header, w->size - header - 8, 8);
  set_address(w, 0x1500);
  BYTES(w, 4, 0, 3, 4, 1);
  BYTES(w, 2, 8);
  END_SEQUENCE(w);
  set(w, length, w->size - length - 8, 8);
}

static void abbreviations(writer_t *w) {
  // stmt_list, str_offsets_base, addr_base, rnglists_base, low_pc addrx, ranges rnglistx
  ABBREVIATION(w, 1, 0x11, true, 0x10, 0x17, 0x72, 0x17, 0x73, 0x17, 0x74, 0x17, 0x11, 0x1b, 0x55, 0x23);
  ABBREVIATION(w, 2, 0x2e, true, 0x11, 0x01, 0x12, 0x06);  // a function: low_pc, high_pc as length
  // inlined: origin ref4, ranges, call_file data1, call_line data1
  ABBREVIATION(w, 3, 0x1d, true, 0x31, 0x13, 0x55, 0x17, 0x58, 0x0b, 0x59, 0x0b);
  // inlined: origin ref_addr, low_pc addrx1, high_pc udata, call_file udata, call_line sdata
  ABBREVIATION(w, 4, 0x1d, false, 0x31, 0x10, 0x11, 0x29, 0x12, 0x0f, 0x58, 0x0f, 0x59, 0x0d);
  ABBREVIATION(w, 5, 0x2e, false, 0x47, 0x15);             // a model: specification ref_udata
  ABBREVIATION(w, 6, 0x2e, false, 0x03, 0x25);             // a declaration: name strx1
  ABBREVIATION(w, 7, 0x3c, true, 0x72, 0x17);              // partial unit: str_offsets_base
  ABBREVIATION(w, 8, 0x2e, false, 0x03, 0x08, 0x6e, 0x0e);  // name string, linkage_name strp
  // inlined: origin ref4, low_pc addr, high_pc data2, call_file data1, call_line data1
  ABBREVIATION(w, 9, 0x1d, false, 0x31, 0x13, 0x11, 0x01, 0x12, 0x05, 0x58, 0x0b, 0x59, 0x0b);
  ABBREVIATION(w, 10, 0x11, true, 0x11, 0x01, 0x10, 0x06);  // version 2 unit: low_pc, stmt_list data4
  ABBREVIATION(w, 11, 0x2e, true, 0x55, 0x06);              // function with ranges data4
  // inlined: origin ref_addr, ranges data4, call_file data1, call_line data2
  ABBREVIATION(w, 12, 0x1d, false, 0x31, 0x10, 0x55, 0x06, 0x58, 0x0b, 0x59, 0x05);
  ABBREVIATION(w, 13, 0x2e, false, 0x03, 0x16, 0x2007, 0x08);  // name indirect, MIPS_linkage_name string
  ABBREVIATION(w, 14, 0x2e, false, 0x03, 0x16);                // name indirect
  // Forms that are only skipped: block1, block2, block4, block, exprloc, data16, flag_present, implicit_const
  put_uleb(w, 15);
  BYTES(w, 0x0b, 0, 0x1c, 0x0a, 0x1d, 0x03, 0x1e, 0x04, 0x1f, 0x09, 0x20, 0x18, 0x21, 0x1e, 0x22, 0x19, 0x23, 0x21,
        0x7f, 0, 0);
  ABBREVIATION(w, 16, 0x11, true, 0x11, 0x01, 0x12, 0x07);  // unit: low_pc, high_pc data8
  ABBREVIATION(w, 17, 0x2e, false, 0x03, 0x99);             // an unknown form
  put(w, 0, 1);
}

// A unit of version 5; returns where it starts and where its length goes.
static size_t begin_entries(writer_t *w, unsigned type, unsigned offset_size, size_t *length) {
  size_t start = w->size;
  if (offset_size == 8) put(w, 0xffffffff, 4);
  *length = w->size;
  put(w, 0, offset_size);
  put(w, 5, 2);
  BYTES(w, (uint8_t)type, 8);
  put(w, 0, offset_size);
  return start;
}

static void end_entries(writer_t *w, size_t length, unsigned offset_size) {
  set(w, length, w->size - length - offset_size, offset_size);
}

static void made_entries(debug_t *d) {
  memset(d, 0, sizeof *d);
  writer_t *w = &d->info;
  line_programs(&d->lines, &d->strings, &d->line_strings);
  size_t new_program = d->lines.size;
  new_unit(&d->lines);
  long_unit(&d->lines);
  STRINGS(&d->line_strings, "long.c");
  abbreviations(&d->abbrev);

  size_t plain = d->strings.size;
  STRINGS(&d->strings, "plain");
  size_t mangled = d->strings.size;
  STRINGS(&d->strings, "_ZN4deep5innerEv");

  put(&d->string_offsets, 0, 8);
  put(&d->string_offsets, plain, 4);

  put(&d->addresses, 0, 8);
  const uint64_t indexed[] = {0x1400, 0x1410, 0x1414, 0x1418, 0x1402};
  for (int i = 0; i < 5; i++) put(&d->addresses, indexed[i], 8);

  writer_t *r = &d->range_lists;
  put(r, 0, 12);             // the header
  size_t offsets = r->size;  // rnglists_base, followed by one offset
  put(r, 4, 4);
  BYTES(r, 7);               // start_length: the whole unit
  put(r, 0x1400, 8);
  put_uleb(r, 0x200);
  put(r, 0, 1);
  size_t mid = r->size;
  BYTES(r, 1, 0);            // base_addressx 0x1400
  BYTES(r, 4, 0, 8);         // offset_pair 0x1400..0x1408
  BYTES(r, 2, 1, 2);         // startx_endx 0x1410..0x1414
  BYTES(r, 3, 3, 4);         // startx_length 0x1418..0x141c
  BYTES(r, 5);               // base_address
  put(r, 0x1420, 8);
  BYTES(r, 4, 0, 4);         // 0x1420..0x1424
  BYTES(r, 6);               // start_end
  put(r, 0x1428, 8);
  put(r, 0x142c, 8);
  BYTES(r, 7);               // start_length
  put(r, 0x1430, 8);
  BYTES(r, 4);
  BYTES(r, 2, 100, 101);     // indexes beyond .debug_addr
  put(r, 0, 1);

  // The unit of names, in the 64-bit format.
  size_t length;
  begin_entries(w, 3, 8, &length);
  put_uleb(w, 7);
  put(w, 8, 8);
  size_t inner = w->size;
  put_uleb(w, 8);
  STRINGS(w, "inner");
  put(w, mangled, 8);
  put(w, 0, 1);
  end_entries(w, length, 8);

  size_t unit = begin_entries(w, 1, 4, &length);
  put_uleb(w, 1);
  put(w, new_program, 4);
  put(w, 8, 4);
  put(w, 8, 4);
  put(w, offsets, 4);
  put_uleb(w, 0);
  put_uleb(w, 0);
  size_t declaration = w->size - unit;
  put_uleb(w, 6);
  put(w, 0, 1);
  size_t model = w->size - unit;
  put_uleb(w, 5);
  put_uleb(w, declaration);
  put_uleb(w, 2);  // the function at 0x1400
  put(w, 0x1400, 8);
  put(w, 0x100, 4);
  put_uleb(w, 3);  // the model, inlined at b.h:7
  put(w, model, 4);
  put(w, mid, 4);
  BYTES(w, 1, 7);
  put_uleb(w, 4);  // inner, inlined into it at c.h:9
  put(w, inner, 4);
  put(w, 4, 1);    // 0x1402
  put_uleb(w, 2);
  BYTES(w, 2, 9);
  put(w, 0, 1);
  size_t itself = w->size - unit;
  put_uleb(w, 9);  // refers to itself, so it has no name; call_file beyond the files
  put(w, itself, 4);
  put(w, 0x1440, 8);
  put(w, 4, 2);
  BYTES(w, 99, 5);
  put(w, 0, 2);
  end_entries(w, length, 4);

  // Version 2: the size of ref_addr is that of an address.
  size_t old = w->size;
  put(w, 0, 4);
  put(w, 2, 2);
  put(w, 0, 4);
  put(w, 8, 1);
  put_uleb(w, 10);
  put(w, 0x1600, 8);
  put(w, 0, 4);
  size_t mips = w->size;
  put_uleb(w, 13);
  BYTES(w, 0x08);
  STRINGS(w, "unused");
  STRINGS(w, "_ZN3old4nameEv");
  size_t indirect = w->size;
  put_uleb(w, 14);
  BYTES(w, 0x0e);  // indirect: strp
  put(w, plain, 4);
  put_uleb(w, 15);
  BYTES(w, 1, 0xaa, 1, 0, 0xaa, 1, 0, 0, 0, 0xaa, 1, 0xaa, 1, 0xaa);
  put(w, 0, 16);
  put_uleb(w, 11);
  put(w, 0, 4);
  put_uleb(w, 12);
  put(w, mips, 8);
  put(w, 64, 4);
  put(w, 2, 1);
  put(w, 300, 2);
  put_uleb(w, 12);
  put(w, indirect, 8);
  put(w, 96, 4);
  put(w, 1, 1);
  put(w, 8, 2);
  put(w, 0, 2);
  set(w, old, w->size - old - 4, 4);
  writer_t *o = &d->ranges;
  put(o, 0x10, 8), put(o, 0x20, 8);         // the function: 0x1610..0x1620 from low_pc
  put(o, UINT64_MAX, 8), put(o, 0x1620, 8);  // a new base
  put(o, 0, 8), put(o, 0x10, 8);
  put(o, 0, 16);
  // at 64 and at 96
  put(o, 0x14, 8), put(o, 0x18, 8);
  put(o, 0, 16);
  put(o, 0x20, 8), put(o, 0x24, 8);
  put(o, 0, 16);

  // A unit that cannot be read to its end: what stands before the unknown form counts.
  size_t broken = begin_entries(w, 1, 4, &length);
  put_uleb(w, 16);
  put(w, 0x1700, 8);
  put(w, 0x100, 8);
  put_uleb(w, 2);
  put(w, 0x1700, 8);
  put(w, 0x10, 4);
  size_t name = w->size - broken;
  put_uleb(w, 8);
  STRINGS(w, "inner");
  put(w, mangled, 4);
  put_uleb(w, 9);
  put(w, name, 4);
  put(w, 0x1700, 8);
  put(w, 4, 2);
  BYTES(w, 0, 3);
  put_uleb(w, 17);
  put(w, 0, 8);
  end_entries(w, length, 4);
}

static const symbol_t entry_symbols[] = {
    {"holder", 0x1400, 0x100, GLOBAL_FUNC, 1},
    {"older", 0x1600, 0x100, GLOBAL_FUNC, 1},
};

static void build_entries(writer_t *elf, uint64_t debug_flags) {
  static debug_t d;
  made_entries(&d);
  build(elf, &(program_t){entry_symbols, 2, 2, &d.lines, &d.strings, &d.line_strings, debug_flags, &d});
}

static void test_made_entries(writer_t *elf) {
  build_entries(elf, 0);
  symbols_t *s = symbols_open(elf->data, elf->size);
  CHECK(s, "open failed");
  if (!s) return;
  FRAMES(s, 0x1400, 0, {"plain", "/comp/a.c", 1}, {"holder", "/comp/rel_d/b.h", 7});
  FRAMES(s, 0x1402, 2, {"deep::inner", "/comp/rel_d/b.h", 2}, {"plain", "/sys/c.h", 9}, {"holder", "/comp/rel_d/b.h", 7});
  // Every kind of entry of a range list, and the gaps between them.
  const uint64_t inside[] = {0x1407, 0x1410, 0x1413, 0x1418, 0x141b, 0x1420, 0x1423, 0x1428, 0x142b, 0x1430, 0x1433};
  for (int i = 0; i < 11; i++)
    FRAMES(s, inside[i], inside[i] - 0x1400, {"plain", NULL, 0}, {"holder", "/comp/rel_d/b.h", 7});
  const uint64_t outside[] = {0x1408, 0x140f, 0x1414, 0x141c, 0x1424, 0x142c, 0x1434, 0x1444};
  for (int i = 0; i < 8; i++) check_no_inlines(s, outside[i], outside[i] + 1);
  FRAMES(s, 0x1440, 0x40, {NULL, NULL, 0}, {"holder", NULL, 0});
  FRAMES(s, 0x1500, 0, {NULL, "/comp/long.c", 5});
  check_no_inlines(s, 0x1600, 0x1614);
  FRAMES(s, 0x1614, 0x14, {"old::name", NULL, 0}, {"older", "sub/one.h", 300});
  FRAMES(s, 0x1620, 0x20, {"plain", NULL, 0}, {"older", "main.c", 8});
  check_no_inlines(s, 0x1624, 0x1700);
  // No symbol reaches here.
  FRAMES(s, 0x1700, 0, {"deep::inner", NULL, 0}, {NULL, NULL, 0});
  symbols_close(s);

  build_entries(elf, 0x800);  // compressed debug sections
  s = symbols_open(elf->data, elf->size);
  CHECK(s, "open failed");
  if (!s) return;
  check_no_inlines(s, 0x1400, 0x1440);
  symbols_close(s);
}

// ---- variables and types put together here ----

enum { UNIT = 1, VARIABLE, UNTYPED, NUMBER, STRUCTURE, MEMBER, NAMELESS, ARRAY, COUNTED, BOUNDED, FROM_ONE, STRIDED,
       ALIAS, OLD_BITS, OLD_MEMBER, GO_TYPE, DECLARED, DEFINED, STATIC, VECTOR, UNCOUNTED };

static void field_abbreviations(writer_t *w) {
  ABBREVIATION(w, UNIT, 0x11, true, 0x13, 0x05, 0x73, 0x17);                         // language, addr_base
  ABBREVIATION(w, VARIABLE, 0x34, false, 0x03, 0x08, 0x49, 0x13, 0x02, 0x18);        // name, type, location
  ABBREVIATION(w, UNTYPED, 0x34, false, 0x03, 0x08, 0x02, 0x18);                     // name, location
  ABBREVIATION(w, NUMBER, 0x24, false, 0x0b, 0x0b);                                  // byte_size
  ABBREVIATION(w, STRUCTURE, 0x13, true, 0x0b, 0x0f);                                // byte_size
  ABBREVIATION(w, MEMBER, 0x0d, false, 0x03, 0x08, 0x49, 0x13, 0x38, 0x0f);          // name, type, data_member_location
  ABBREVIATION(w, NAMELESS, 0x0d, false, 0x49, 0x13, 0x38, 0x0f);                    // type, data_member_location
  ABBREVIATION(w, ARRAY, 0x01, true, 0x49, 0x13);                                    // type
  ABBREVIATION(w, COUNTED, 0x21, false, 0x37, 0x0f);                                 // count
  ABBREVIATION(w, BOUNDED, 0x21, false, 0x2f, 0x07);                                 // upper_bound
  ABBREVIATION(w, FROM_ONE, 0x21, false, 0x22, 0x0b, 0x2f, 0x0b);                    // lower_bound, upper_bound
  ABBREVIATION(w, STRIDED, 0x01, true, 0x49, 0x13, 0x51, 0x0b);                      // type, byte_stride
  ABBREVIATION(w, ALIAS, 0x16, false, 0x49, 0x13);                                   // type
  ABBREVIATION(w, OLD_BITS, 0x0d, false, 0x03, 0x08, 0x49, 0x13, 0x0b, 0x0b, 0x0c, 0x0b, 0x0d, 0x0b, 0x38, 0x0a);
  ABBREVIATION(w, OLD_MEMBER, 0x0d, false, 0x03, 0x08, 0x49, 0x13, 0x38, 0x0a);      // the location is a block
  ABBREVIATION(w, GO_TYPE, 0x13, true, 0x03, 0x08, 0x0b, 0x0b, 0x2900, 0x0b);        // name, byte_size, kind
  ABBREVIATION(w, DECLARED, 0x34, false, 0x6e, 0x08, 0x49, 0x13, 0x3c, 0x19);        // linkage_name, type, declaration
  ABBREVIATION(w, DEFINED, 0x34, false, 0x47, 0x13, 0x02, 0x18);                     // specification, location
  ABBREVIATION(w, STATIC, 0x0d, false, 0x03, 0x08, 0x49, 0x13, 0x3f, 0x19);          // name, type, external
  ABBREVIATION(w, VECTOR, 0x01, true, 0x49, 0x13, 0x2107, 0x19);                     // type, GNU_vector
  ABBREVIATION(w, UNCOUNTED, 0x21, false);
  put(w, 0, 1);
}

typedef struct {
  writer_t info, abbrev, addresses;
  size_t unit;
  symbol_t symbols[64];
  size_t symbol_count;
} fields_program_t;

static size_t entry(fields_program_t *p, unsigned code) {
  size_t at = p->info.size - p->unit;
  put_uleb(&p->info, code);
  return at;
}

static size_t number_type(fields_program_t *p, unsigned size) {
  size_t at = entry(p, NUMBER);
  put(&p->info, size, 1);
  return at;
}

static size_t structure_type(fields_program_t *p, uint64_t size) {
  size_t at = entry(p, STRUCTURE);
  put_uleb(&p->info, size);
  return at;
}

static void member(fields_program_t *p, const char *name, size_t type, uint64_t at) {
  entry(p, name ? MEMBER : NAMELESS);
  if (name) put_bytes(&p->info, name, strlen(name) + 1);
  put(&p->info, type, 4);
  put_uleb(&p->info, at);
}

static void end_children(fields_program_t *p) { put(&p->info, 0, 1); }

static size_t array_type(fields_program_t *p, size_t element, uint64_t count) {
  size_t at = entry(p, ARRAY);
  put(&p->info, element, 4);
  entry(p, COUNTED);
  put_uleb(&p->info, count);
  end_children(p);
  return at;
}

static size_t alias_type(fields_program_t *p, size_t type) {
  size_t at = entry(p, ALIAS);
  put(&p->info, type, 4);
  return at;
}

static uint64_t object(fields_program_t *p, const char *symbol, uint64_t size) {
  uint64_t address = 0x1000 + 0x40 * p->symbol_count;
  CHECK(p->symbol_count < sizeof p->symbols / sizeof *p->symbols, "too many symbols");
  p->symbols[p->symbol_count++] = (symbol_t){symbol, address, size, GLOBAL_OBJECT, 1};
  return address;
}

static void variable_at(fields_program_t *p, const char *name, size_t type, uint64_t address) {
  entry(p, VARIABLE);
  put_bytes(&p->info, name, strlen(name) + 1);
  put(&p->info, type, 4);
  BYTES(&p->info, 9, 3);
  put(&p->info, address, 8);
}

static void variable(fields_program_t *p, const char *name, size_t type, uint64_t size) {
  variable_at(p, name, type, object(p, name, size));
}

static size_t begin_fields(fields_program_t *p, unsigned language) {
  size_t length;
  p->unit = begin_entries(&p->info, 1, 4, &length);
  entry(p, UNIT);
  put(&p->info, language, 2);
  put(&p->info, 8, 4);
  return length;
}

static void end_fields(fields_program_t *p, size_t length) {
  end_children(p);
  end_entries(&p->info, length, 4);
}

#define LONG_NAME "a_name_that_goes_on_and_on_until_there_is_hardly_any_room_left_for_what_lies_in_the_structur"

// The four ways to write a fixed address, and variables that are not in one piece.
static void made_locations(fields_program_t *p, size_t pair) {
  writer_t *w = &p->info;
  const struct {
    const char *name;
    uint8_t operation;
  } forms[] = {{"indexed", 0xa1}, {"indexed_by_gnu", 0xfb}};
  put(&p->addresses, 0, 8);
  for (unsigned i = 0; i < 2; i++) {
    put(&p->addresses, object(p, forms[i].name, 8), 8);
    entry(p, VARIABLE);
    put_bytes(w, forms[i].name, strlen(forms[i].name) + 1);
    put(w, pair, 4);
    BYTES(w, 2, forms[i].operation, (uint8_t)i);
  }
  put(&p->addresses, object(p, "merged", 8) - 0x18, 8);
  entry(p, VARIABLE);
  STRINGS(w, "merged");
  put(w, pair, 4);
  BYTES(w, 4, 0xa1, 2, 0x23, 0x18);

  uint64_t second = object(p, "split.1", 4), first = object(p, "split.0", 4);
  size_t four = number_type(p, 4), long_four = structure_type(p, 16);
  member(p, "a", four, 0);
  member(p, "gone", four, 4);
  member(p, "pair", pair, 8);
  end_children(p);
  entry(p, VARIABLE);
  STRINGS(w, "split");
  put(w, long_four, 4);
  BYTES(w, 28, 3);
  put(w, first, 8);
  BYTES(w, 0x93, 4, 0x93, 8, 3);  // the second and the third number do not exist any more
  put(w, second, 8);
  BYTES(w, 0x93, 4);
  BYTES(w, 0x30, 0x9f, 0x93, 4);  // what is no address ends the list

  uint64_t defined = object(p, "_ZN4shop4pairE", 8);
  size_t declaration = entry(p, DECLARED);
  STRINGS(w, "_ZN4shop4pairE");
  put(w, pair, 4);
  entry(p, DEFINED);
  put(w, declaration, 4);
  BYTES(w, 9, 3);
  put(w, defined, 8);
}

static void made_types(fields_program_t *p) {
  writer_t *w = &p->info;
  size_t length = begin_fields(p, 0x1d);
  size_t four = number_type(p, 4), nothing = number_type(p, 0), pair = structure_type(p, 8);
  member(p, "left", four, 0);
  member(p, "right", four, 4);
  end_children(p);
  made_locations(p, pair);

  size_t itself = structure_type(p, 16);
  member(p, "inner", itself, 0);
  end_children(p);
  variable(p, "holds_itself", itself, 16);
  size_t shifted = structure_type(p, 16);
  member(p, "x", four, 0);
  member(p, NULL, shifted, 4);
  end_children(p);
  variable(p, "holds_itself_unnamed", shifted, 16);
  size_t circle = alias_type(p, 0);
  size_t other = alias_type(p, circle);
  set(w, p->unit + circle + 1, other, 4);
  variable(p, "alias_of_itself", circle, 8);
  size_t array = array_type(p, four, 4);
  set(w, p->unit + array + 1, array, 4);
  variable(p, "array_of_itself", array, 16);

  size_t deep = pair;
  for (int i = 0; i < 1000; i++) {
    size_t outer = structure_type(p, 8);
    member(p, NULL, deep, 0);
    end_children(p);
    deep = outer;
  }
  variable(p, "deep", deep, 8);

  size_t strange = structure_type(p, 32);
  member(p, "empty", nothing, 4);
  member(p, "x", four, 4);
  member(p, "missing", 0xffffff, 8);
  member(p, "far", four, UINT64_MAX - 1);
  member(p, "one", four, 16);
  member(p, "two", four, 18);
  member(p, "", four, 24);
  entry(p, STATIC);
  STRINGS(w, "common");
  put(w, four, 4);
  end_children(p);
  variable(p, "strange", strange, 32);

  variable(p, "no_elements", array_type(p, four, 0), 8);
  variable(p, "elements_of_nothing", array_type(p, nothing, 8), 8);
  variable(p, "too_many", array_type(p, four, UINT64_MAX / 2), 8);
  size_t bounded = entry(p, ARRAY);
  put(w, four, 4);
  entry(p, BOUNDED);
  put(w, UINT64_MAX, 8);
  end_children(p);
  variable(p, "without_end", bounded, 8);
  size_t from_one = entry(p, ARRAY);
  put(w, four, 4);
  entry(p, FROM_ONE);
  BYTES(w, 1, 4);
  end_children(p);
  variable(p, "from_one", from_one, 16);
  size_t strided = entry(p, STRIDED);
  put(w, four, 4);
  put(w, 0, 1);
  entry(p, COUNTED);
  put_uleb(w, 4);
  end_children(p);
  variable(p, "strided", strided, 16);
  size_t flat = entry(p, ARRAY);
  put(w, four, 4);
  for (int i = 0; i < 9; i++) entry(p, COUNTED), put_uleb(w, i ? 1 : 2);
  end_children(p);
  variable(p, "nine_dimensions", flat, 8);

  // As compilers wrote them until version 3: the bits are counted from the highest one of 4 bytes.
  size_t one = number_type(p, 1), old = structure_type(p, 8);
  entry(p, OLD_BITS);
  STRINGS(w, "bits");
  put(w, four, 4);
  BYTES(w, 4, 32 - 3, 3, 2, 0x23, 0);
  entry(p, OLD_MEMBER);
  STRINGS(w, "behind");
  put(w, one, 4);
  BYTES(w, 2, 0x23, 1);
  end_children(p);
  variable(p, "old", old, 8);

  // The first vector has eight truth values of one bit each.
  size_t vectors[2];
  for (int i = 0; i < 2; i++) {
    vectors[i] = entry(p, VECTOR);
    put(w, i ? four : one, 4);
    entry(p, COUNTED);
    put_uleb(w, i ? 2 : 8);
    end_children(p);
  }
  size_t masked = structure_type(p, 16);
  member(p, "mask", vectors[0], 0);
  member(p, "last", four, 4);
  member(p, "values", vectors[1], 8);
  end_children(p);
  variable(p, "masked", masked, 16);

  // The object has room for four more numbers.
  size_t more = entry(p, ARRAY);
  put(w, four, 4);
  entry(p, UNCOUNTED);
  end_children(p);
  size_t open = structure_type(p, 8);
  member(p, "count", four, 0);
  member(p, "size", four, 4);
  member(p, "more", more, 8);
  end_children(p);
  variable(p, "open", open, 24);
  variable(p, "replaced", pair, 24);
  variable_at(p, "one_name", pair, object(p, "another_name", 8));
  variable_at(p, "name", pair, object(p, "another_name_2", 8));
  variable_at(p, "calls", pair, object(p, "step.calls.3", 8));
  variable_at(p, "calls", pair, object(p, "calls.lto_priv.0", 8));
  variable_at(p, "calls", pair, object(p, "recalls.0", 8));
  variable_at(p, "calls", pair, object(p, "_ZZ4stepvE5calls", 8));
  variable_at(p, "calls", pair, object(p, "_ZZ4stepvE15callscallscalls", 8));
  variable_at(p, "calls", pair, object(p, "_ZN12_GLOBAL__N_15callsE", 8));

  entry(p, UNTYPED);
  STRINGS(w, "untyped");
  BYTES(w, 9, 3);
  put(w, object(p, "untyped", 8), 8);
  variable(p, "wrong_type", 0xfffffff0, 8);
  variable(p, "inside_of_an_entry", pair + 1, 8);
  variable(p, "too_large", array_type(p, four, 9), 32);
  variable(p, "agreed", pair, 8);
  variable_at(p, "agreed", alias_type(p, pair), p->symbols[p->symbol_count - 1].address);
  variable(p, "disputed", pair, 8);
  variable_at(p, "disputed", four, p->symbols[p->symbol_count - 1].address);
  variable(p, LONG_NAME, pair, 8);
  end_fields(p, length);
}

static size_t go_structure(fields_program_t *p, const char *name, unsigned kind, size_t number) {
  size_t at = entry(p, GO_TYPE);
  put_bytes(&p->info, name, strlen(name) + 1);
  BYTES(&p->info, 8, (uint8_t)kind);
  member(p, "x", number, 4);
  end_children(p);
  return at;
}

static void made_languages(fields_program_t *p) {
  size_t length = begin_fields(p, 0x16);
  size_t four = number_type(p, 4);
  variable(p, "main.box", go_structure(p, "main.Box", 25, four), 8);
  variable(p, "main.generic", go_structure(p, "main.Pair[sync.Mutex]", 25, four), 8);
  variable(p, "main.other", go_structure(p, "example.com/shop.Box", 25, four), 8);
  variable(p, "main.names", go_structure(p, "main.Names", 23, four), 8);
  variable(p, "main.mutex", go_structure(p, "sync.Mutex", 25, four), 8);
  variable(p, "main.pointer", go_structure(p, "sync/atomic.Pointer[example.com/shop.Box]", 25, four), 8);
  variable(p, "main.pool", go_structure(p, "unique.Handle[example.com/shop.Box]", 25, four), 8);
  variable(p, "main.counts", array_type(p, four, 4), 16);
  end_fields(p, length);
  const struct {
    const char *name;
    unsigned language;
  } others[] = {{"rust", 0x1c}, {"fortran", 0x0e}, {"cpp20", 0x2b}, {"unknown", 0x7fff}};
  for (int i = 0; i < 4; i++) {
    length = begin_fields(p, others[i].language);
    variable(p, others[i].name, array_type(p, number_type(p, 4), 4), 16);
    end_fields(p, length);
  }
}

static void build_fields(writer_t *elf) {
  static fields_program_t p;
  static debug_t d;
  memset(&p, 0, sizeof p);
  memset(&d, 0, sizeof d);
  field_abbreviations(&d.abbrev);
  made_types(&p);
  made_languages(&p);
  d.info = p.info;
  d.addresses = p.addresses;
  build(elf, &(program_t){p.symbols, p.symbol_count, 2, &d.lines, &d.strings, &d.line_strings, 0, &d});
}

static void test_made_fields(writer_t *elf) {
  build_fields(elf);
  symbols_t *s = symbols_open(elf->data, elf->size);
  CHECK(s, "open failed");
  if (!s) return;
  check_field(s, "indexed", 4, 4, "indexed.right");
  check_field(s, "indexed_by_gnu", 0, 4, "indexed_by_gnu.left");
  check_field(s, "merged", 4, 4, "merged.right");
  check_field(s, "split.0", 0, 4, "split.a");
  check_field(s, "split.0", 1, 1, "split.a+1");
  check_field(s, "split.0", 1, 4, "split.0+1");
  check_field(s, "split.1", 0, 4, "split.pair.right");
  check_field(s, "split.1", 0, 0, "split.pair.right");
  check_field(s, "_ZN4shop4pairE", 4, 4, "shop::pair.right");
  check_field(s, "masked", 0, 1, "masked");
  check_field(s, "masked", 1, 1, "masked+1");
  check_field(s, "masked", 4, 4, "masked.last");
  check_field(s, "masked", 12, 4, "masked.values[1]");
  check_field(s, "open", 4, 4, "open.size");
  check_field(s, "open", 12, 4, "open+12");
  check_field(s, "replaced", 4, 4, "replaced+4");
  check_field(s, "another_name", 4, 4, "another_name+4");
  check_field(s, "another_name_2", 4, 4, "another_name_2+4");
  check_field(s, "step.calls.3", 4, 4, "step.calls.3.right");
  check_field(s, "calls.lto_priv.0", 4, 4, "calls.lto_priv.0.right");
  check_field(s, "recalls.0", 4, 4, "recalls.0+4");
  check_field(s, "_ZZ4stepvE5calls", 4, 4, "step::calls.right");
  check_field(s, "_ZZ4stepvE15callscallscalls", 4, 4, "step::callscallscalls+4");
  check_field(s, "_ZN12_GLOBAL__N_15callsE", 4, 4, "(anonymous namespace)::calls.right");

  check_field(s, "holds_itself", 4, 4, "holds_itself+4");
  check_field(s, "holds_itself", 0, 0, "holds_itself");
  check_field(s, "holds_itself_unnamed", 0, 4, "holds_itself_unnamed.x");
  check_field(s, "holds_itself_unnamed", 8, 4, "holds_itself_unnamed+8");
  check_field(s, "alias_of_itself", 4, 4, "alias_of_itself+4");
  check_field(s, "array_of_itself", 4, 4, "array_of_itself+4");
  check_field(s, "deep", 4, 4, "deep+4");
  check_field(s, "strange", 4, 4, "strange.x");
  check_field(s, "strange", 8, 4, "strange+8");
  check_field(s, "strange", 16, 4, "strange+16");
  check_field(s, "strange", 18, 1, "strange+18");
  check_field(s, "strange", 21, 1, "strange.two+3");
  check_field(s, "strange", 24, 4, "strange+24");
  check_field(s, "strange", 0, 4, "strange");
  check_field(s, "strange", 31, 4, "strange+31");
  check_field(s, "strange", 4, UINT64_MAX, "strange+4");
  const char *const plain[] = {"no_elements", "elements_of_nothing", "too_many", "without_end", "from_one", "strided",
                               "nine_dimensions", "untyped", "wrong_type", "too_large", "disputed", "main.names",
                               "main.mutex", "main.pointer", "main.pool", "rust", "fortran"};
  for (size_t i = 0; i < sizeof plain / sizeof *plain; i++) {
    char expected[96];
    snprintf(expected, sizeof expected, "%s+4", plain[i]);
    check_field(s, plain[i], 4, 4, expected);
    check_field(s, plain[i], 4, 0, expected);
    check_field(s, plain[i], 0, 4, plain[i]);
  }
  check_field(s, "old", 0, 1, "old");
  check_field(s, "old", 1, 1, "old.behind");
  check_field(s, "old", 0, 4, "old");
  check_field(s, "agreed", 4, 4, "agreed.right");
  check_field(s, LONG_NAME, 4, 4, LONG_NAME "+4");
  check_field(s, "main.box", 4, 4, "main.box.x");
  check_field(s, "main.generic", 4, 4, "main.generic.x");
  check_field(s, "main.other", 4, 4, "main.other.x");
  check_field(s, "main.counts", 8, 4, "main.counts[2]");
  check_field(s, "cpp20", 4, 4, "cpp20[1]");
  check_field(s, "unknown", 4, 4, "unknown[1]");

  // The end of a name is never left out without a sign.
  uint64_t address = 0;
  char out[96];
  CHECK(symbols_find_object(s, "indexed", &address), "indexed is missing");
  const struct {
    size_t room;
    const char *expected;
  } rooms[] = {{14, "indexed.right"}, {13, "indexed+4"}, {10, "indexed+4"}, {9, "index..."}, {5, "i..."}};
  for (int i = 0; i < 5; i++) {
    CHECK(symbols_describe(s, address + 4, 4, out, rooms[i].room) && same(out, rooms[i].expected),
          "in %zu bytes expected %s, got %s", rooms[i].room, rooms[i].expected, out);
  }
  CHECK(!symbols_describe(s, 0x1ff0, 4, out, sizeof out), "something was found where nothing is");
  symbols_close(s);
}

static const struct {
  const char *raw, *expected;  // null where the name stays as it is
} names[] = {
    {"plain", NULL},
    {"_ZN5outer5inner3BoxC1Ei", "outer::inner::Box::Box"},
    {"_ZN5outer3BoxD0Ev", "outer::Box::~Box"},
    {"_ZNK5outer3Box3getEv", "outer::Box::get"},
    {"_ZNVKR1a1bEv", "a::b"},
    {"_ZNSt6vectorIiSaIiEE9push_backERKi", "std::vector<...>::push_back"},
    {"_ZNSt3__16vectorIN2ns1TENS_9allocatorIS2_EEE5clearEv", "std::__1::vector<...>::clear"},
    {"_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE6appendEPKc",
     "std::__cxx11::basic_string<...>::append"},
    {"_ZN3FooB5cxx113barEv", "Foo::bar"},
    {"_ZN3BoxIiEC2Ev", "Box<...>::Box"},
    {"_ZSt4sortIPiEvT_S1_", "std::sort<...>"},
    {"_ZL6helperi", "helper"},
    {"_ZN12_GLOBAL__N_1L5countE", "(anonymous namespace)::count"},
    {"_ZN2ns3fooEv.cold", "ns::foo"},
    {"_Z3fooILi3ELb1EEvv", "foo<...>"},
    {"_Z3fooIFviEPA4_iM1SKFvvEEvv", "foo<...>"},
    {"_Z3fooIJidEEvDpT_", "foo<...>"},
    {"_Z3fooIN1a1bIT_EEDnEvv", "foo<...>"},
    {"_ZN4core3fmt5write17h0123456789abcdefE", "core::fmt::write"},
    {"_ZN4core3ptr42drop_in_place$LT$alloc..string..String$GT$17h0123456789abcdefE",
     "core::ptr::drop_in_place<alloc::string::String>"},
    {"_ZN45_$LT$foo..Bar$u20$as$u20$core..fmt..Debug$GT$3fmt17h0123456789abcdefE",
     "<foo::Bar as core::fmt::Debug>::fmt"},
    {"_ZN3a$Z17h0123456789abcdefE", NULL},
    {"_ZN1AplERKS_", "A::operator+"},
    {"_ZlsRSoRK3Foo", "operator<<"},
    {"_ZN3FoocvbEv", "Foo::operator (...)"},
    {"_ZZ4mainE5count", "main::count"},
    {"_ZZN3foo3barEiE1x_0", "foo::bar::x"},
    {"_ZZ4mainENKUlvE_clEv", "main::{lambda}"},
    {"_ZZ4mainENK3$_0clEv", "main::{lambda}"},
    {"_ZZN5Queue3popEvENKUliE0_clEi", "Queue::pop::{lambda}"},
    {"_ZNSt6thread11_State_implINS_8_InvokerISt5tupleIJZ4mainEUlvE_EEEEE6_M_runEv", "std::thread::_State_impl<...>::_M_run"},
    {"_ZNSsC1Ev", "std::string::string"},
    {"_ZNKSbIwSt11char_traitsIwESaIwEE13get_allocatorEv", "std::basic_string<...>::get_allocator"},
    {"_ZZ4mainEs", NULL},
    {"_ZZ4main", NULL},
    {"_ZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZ1aE1b", NULL},
    {"_ZN1AqqEv", NULL},
    {"_ZTV3Box", NULL},
    {"_Z3fooIXadL_Z1aEEEvv", NULL},
    {"_Z", NULL},
    {"_ZN", NULL},
    {"_ZNE", NULL},
    {"_ZN3abc", NULL},
    {"_ZN3fooC1E3barE", "foo::foo"},  // what follows the name is its parameters
    {"_Z9ab", NULL},
    {"_Z99999999999999999999ab", NULL},
    {"_Z1aI", NULL},
    {"_Z1aIL", NULL},
    {"_Z1aIPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPiEvv", NULL},
    {"_Z1aIJJJJJJJJJJJJJJJJJJJJJJJJJJJJJJJJJJJJJJJJJJJJiEvv", NULL},
    {"_RNvC8withdraw4main", "withdraw::main"},
    {"_RNvC8withdraw4main.llvm.1234", "withdraw::main"},
    {"_RNCNCNvCsdXmGhQgai4c_8withdraw4main00B5_", "withdraw::main::{closure}::{closure}"},
    {"_RNSC1a6vtable", "a::{shim:vtable}"},
    {"_RINvNtCsa3cMq7ZNDvQ_3std2rt15handle_rt_paniciEB4_", "std::rt::handle_rt_panic<...>"},
    {"_RNvMNtCseq9rG7H8hae_4core3stre9from_utf8", "<str>::from_utf8"},
    {"_RNvXs1g_NtCseq9rG7H8hae_4core3fmtReNtB6_5Debug3fmtB8_", "<&str as core::fmt::Debug>::fmt"},
    {"_RNvXs1h_NtCseq9rG7H8hae_4core3fmtQShNtB6_5Debug3fmtCsiBxpaKtRvtz_14rustc_demangle",
     "<&mut [u8] as core::fmt::Debug>::fmt"},
    {"_RNvXs0_NtCseq9rG7H8hae_4core3anyDNtB5_3AnyNtNtB7_6marker4SendEL_NtNtB7_3fmt5Debug3fmt",
     "<dyn core::any::Any + core::marker::Send as core::fmt::Debug>::fmt"},
    {"_RNvYNtC1a3BarNtC4core4Drop4drop", "<a::Bar as core::Drop>::drop"},
    {"_RNvMC1aTmtE3foo", "<(u32, u16)>::foo"},
    {"_RNvMC1aAhj8_3foo", "<[u8; ...]>::foo"},
    {"_RNvMC1aFUKCmEu3foo", "<fn(...)>::foo"},
    {"_RNvMC1aDG_INtC1b2FnTRL0_eEEp6OutputuEL_3foo", "<dyn b::Fn<...>>::foo"},
    {"_RNvMC1aPOz3foo", "<*const *mut !>::foo"},
    {"_RINvC1a3fooKb1_Kc41_E", "a::foo<...>"},
    {"_RINvC1a3fooKRe61_E", "a::foo<...>"},
    {"_RNvC1au7gdel_5qa", NULL},
    {"_R", NULL},
    {"_RN", NULL},
    {"_RNvC1a", NULL},
    {"_RNvB_3foo", NULL},
    {"_RNvC1a3foo_junk", NULL},
    {"_RNvC1a99foo", NULL},
    {"_RIC1a", NULL},
    {"_RNvMC1aRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRR"
     "RRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRh3foo", NULL},
};
enum { NAMES = sizeof names / sizeof *names };

static void build_names(writer_t *elf) {
  static symbol_t symbols[NAMES];
  for (int i = 0; i < NAMES; i++) symbols[i] = (symbol_t){names[i].raw, 0x1000 + 16u * (unsigned)i, 16, GLOBAL_FUNC, 1};
  build(elf, &(program_t){.symbols = symbols, .symbol_count = NAMES, .symbol_section_type = 2});
}

static void test_names(writer_t *elf) {
  build_names(elf);
  symbols_t *s = symbols_open(elf->data, elf->size);
  CHECK(s, "open failed");
  if (!s) return;
  for (int i = 0; i < NAMES; i++)
    check_place(s, 0x1000 + 16u * (unsigned)i, names[i].expected ? names[i].expected : names[i].raw, 0, NULL, 0);
  symbols_close(s);
}

// ---- damaged files ----

static uint64_t state = 1;
static uint64_t next(void) {
  uint64_t z = state += 0x9e3779b97f4a7c15ull;
  z = (z ^ z >> 30) * 0xbf58476d1ce4e5b9ull;
  z = (z ^ z >> 27) * 0x94d049bb133111ebull;
  return z ^ z >> 31;
}

static size_t touched;  // keeps the reads of names from being left out

static void look_up_fields(symbols_t *s) {
  static const char *const objects[] = {"shop", "matrix", "sums.0", "_ZN4shop3boxE", "main.box", "main.counts",
                                        "strange", "split.0", "split.1", "holds_itself", "old", "deep", "indexed", "merged"};
  for (size_t i = 0; i < sizeof objects / sizeof *objects; i++) {
    uint64_t address;
    if (!symbols_find_object(s, objects[i], &address)) continue;
    for (int k = 0; k < 4; k++) {
      char field[96];
      uint64_t offset = next() % (i ? 32 : 176);
      if (symbols_describe(s, address + offset, next() % 9, field, sizeof field)) touched += strlen(field);
    }
  }
}

static void look_up(const uint8_t *data, size_t size) {
  symbols_t *s = symbols_open(data, size);
  if (!s) return;
  const uint64_t starts[] = {0x270, 0x1000, 0x1100, 0x1400, 0x1600, 0x10170, 0x101b0, 0x101f0, 0x11000, 0};
  for (int i = 0; i < 80; i++) {
    uint64_t address = starts[i % 10] + next() % 0x140, offset, extent;
    place_t p, frames[8];
    uint32_t count = symbols_frames(s, address, frames, 1 + (uint32_t)(next() % 8));
    for (uint32_t k = 0; k < count; k++) {
      if (frames[k].function) touched += strlen(frames[k].function);
      if (frames[k].file) touched += strlen(frames[k].file);
    }
    if (symbols_place(s, address, &p)) touched += strlen(p.function ? p.function : p.file);
    const char *name;
    if (symbols_object(s, address, &name, &offset, &extent)) touched += strlen(name);
    char field[64];
    if (symbols_describe(s, address, next() % 10, field, 1 + next() % sizeof field)) touched += strlen(field);
    if (symbols_address(s, next() % (size + 1), &offset)) touched++;
    if (symbols_code_address(s, next() % (size + 1), &offset)) touched++;
  }
  look_up_fields(s);
  symbols_close(s);
}

static void damage(uint8_t *data, size_t size) {
  uint64_t table = 0, sections = 0;
  if (size >= 64) {
    for (int i = 7; i >= 0; i--) table = table << 8 | data[40 + i];
    sections = (uint64_t)data[60] | (uint64_t)data[61] << 8;
  }
  const uint64_t lengths[] = {0, 1, 0x7f, 0xff, 0xffff, 0xfffffff0u, 0xffffffffu, size, size - 1, UINT64_MAX};
  for (int changes = 1 + (int)(next() % 8); changes > 0; changes--) {
    unsigned width = 1u << (next() % 4);
    uint64_t value = next() % 3 ? lengths[next() % 10] : next(), at = next() % size;
    int kind = (int)(next() % 4);
    if (kind == 0) {
      data[at] ^= (uint8_t)(1u << (next() % 8));
      continue;
    }
    // Mostly into the headers, where the offsets and lengths are.
    if (kind == 2 && sections && table < size) at = table + next() % (sections * 64);
    if (kind == 3) at = next() % 0x200 % size;
    for (unsigned i = 0; i < width && at < size && i < size - at; i++) data[at + i] = (uint8_t)(value >> 8 * i);
  }
}

static void test_damaged(const uint8_t *data, size_t size, int variants) {
  for (int i = 0; i < variants; i++) {
    size_t length = next() % 8 ? size : next() % size;
    // A copy of exactly that length, so that the sanitizer sees any read beyond it.
    uint8_t *copy = malloc(length ? length : 1);
    if (!copy) exit(1);
    memcpy(copy, data, length);
    if (length) damage(copy, length);
    look_up(copy, length);
    free(copy);
  }
}

int main(int argc, char **argv) {
  if (argc != 2) {
    fprintf(stderr, "usage: %s tests/data\n", argv[0]);
    return 2;
  }
  const struct {
    const char *name;
    void (*test)(symbols_t *);
  } programs[] = {{"shapes.elf", test_shapes}, {"dwarf4.elf", test_dwarf4}, {"cpp.elf", test_cpp},
                  {"pie.elf", test_pie}, {"shapes.elf", test_shapes_frames}, {"inline5.elf", test_inline5},
                  {"inline4.elf", test_inline4}, {"inlinecpp.elf", test_inline_cpp}, {"packed.elf", test_inline5},
                  {"fields4.elf", test_fields4}, {"fields5.elf", test_fields5}, {"fieldscpp.elf", test_fields_cpp}};
  int damaged = 0;
  for (size_t i = 0; i < sizeof programs / sizeof *programs; i++) {
    buffer_t file = load(argv[1], programs[i].name);
    symbols_t *s = symbols_open(file.data, file.size);
    CHECK(s, "cannot open %s", programs[i].name);
    if (s) programs[i].test(s);
    symbols_close(s);
    test_damaged(file.data, file.size, 4000);
    damaged += 4000;
    free(file.data);
  }

  static writer_t elf;
  CHECK(!symbols_open("\177ELF\1\1", 6), "a short file was opened");
  static const uint8_t wrong[64] = {0x7f, 'E', 'L', 'F', 1, 1};
  CHECK(!symbols_open(wrong, sizeof wrong), "a 32-bit file was opened");
  CHECK(!symbols_open(NULL, 0), "nothing was opened");
  test_made_programs(&elf);
  static writer_t lines, strings, line_strings;
  line_programs(&lines, &strings, &line_strings);
  build(&elf, &(program_t){plain_symbols, sizeof plain_symbols / sizeof *plain_symbols, 2, &lines, &strings,
                           &line_strings, 0, NULL});
  test_damaged(elf.data, elf.size, 8000);
  test_names(&elf);
  build_names(&elf);
  test_damaged(elf.data, elf.size, 4000);
  test_made_entries(&elf);
  build_entries(&elf, 0);
  test_damaged(elf.data, elf.size, 20000);
  test_made_fields(&elf);
  build_fields(&elf);
  test_damaged(elf.data, elf.size, 20000);

  CHECK(touched, "the damaged files gave nothing to read");
  printf("symbols: %d checks, %d failed, %d damaged files\n", checks, failures, damaged + 8000 + 4000 + 20000 + 20000);
  return failures ? 1 : 0;
}
