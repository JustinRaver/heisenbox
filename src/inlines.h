// The functions that the compiler has inlined at an address, from the DWARF entries in .debug_info
// (versions 2 to 5). Split DWARF, supplementary files and type units are not read. The entries of a
// unit are read when an address in it is first looked up.
#ifndef HEISENBOX_INLINES_H
#define HEISENBOX_INLINES_H

#include "bytes.h"

// The sections as they are in the file, empty where there is none. The tables of strings are cut
// after their last terminator.
typedef struct {
  bytes_t info, abbrev, strings, line_strings, string_offsets, addresses, ranges, range_lists;
} dwarf_t;

typedef struct inlines inlines_t;

#define NO_LINE_PROGRAM UINT64_MAX

typedef struct {
  name_t *name;           // `raw` is null if unknown; `pretty` is null where `raw` may be a mangled name
  uint64_t line_program;  // offset in .debug_line of the program whose files `call_file` counts
  uint64_t call_file, call_line;  // where it was inlined; UINT64_MAX and 0 if unknown
  size_t unit, node;      // where the reader is
} inlined_t;

// `code` holds the ranges of the executable sections and must live as long as the result, as the
// bytes of the sections do. Null if there is no memory.
inlines_t *inlines_open(const dwarf_t *sections, const spans_t *code);
void inlines_close(inlines_t *in);

// The innermost function inlined at the address. False if none is.
bool inlines_find(inlines_t *in, uint64_t address, inlined_t *out);

// The next one outward. False if what holds `frame` was not inlined itself.
bool inlines_outer(inlines_t *in, inlined_t *frame);

#endif
