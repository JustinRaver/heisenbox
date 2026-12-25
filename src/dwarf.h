// The units and entries of .debug_info (versions 2 to 5), for the readers of functions and of variables.
// Split DWARF, supplementary files and type units are not read.
#ifndef HEISENBOX_DWARF_H
#define HEISENBOX_DWARF_H

#include "bytes.h"

// The sections as they are in the file, empty where there is none. The tables of strings are cut
// after their last terminator.
typedef struct {
  bytes_t info, abbrev, strings, line_strings, string_offsets, addresses, ranges, range_lists;
} dwarf_sections_t;

enum {
  FORM_ADDR = 0x01, FORM_BLOCK2 = 0x03, FORM_BLOCK4, FORM_DATA2, FORM_DATA4, FORM_DATA8, FORM_STRING, FORM_BLOCK,
  FORM_BLOCK1, FORM_DATA1, FORM_FLAG, FORM_SDATA, FORM_STRP, FORM_UDATA, FORM_REF_ADDR, FORM_REF1, FORM_REF2,
  FORM_REF4, FORM_REF8, FORM_REF_UDATA, FORM_INDIRECT, FORM_SEC_OFFSET, FORM_EXPRLOC, FORM_FLAG_PRESENT, FORM_STRX,
  FORM_ADDRX, FORM_REF_SUP4, FORM_STRP_SUP, FORM_DATA16, FORM_LINE_STRP, FORM_REF_SIG8, FORM_IMPLICIT_CONST,
  FORM_LOCLISTX, FORM_RNGLISTX, FORM_REF_SUP8, FORM_STRX1, FORM_STRX2, FORM_STRX3, FORM_STRX4, FORM_ADDRX1,
  FORM_ADDRX2, FORM_ADDRX3, FORM_ADDRX4,
  // What GNU tools write for split and supplementary files; the sizes are known, what they point to is not read.
  FORM_GNU_ADDR_INDEX = 0x1f01, FORM_GNU_STR_INDEX = 0x1f02, FORM_GNU_REF_ALT = 0x1f20, FORM_GNU_STRP_ALT = 0x1f21
};

#define NOWHERE UINT64_MAX
#define NO_LINE_PROGRAM UINT64_MAX

// References from entry to entry are followed this far.
enum { DEEPEST_ORIGIN = 16 };

typedef struct {
  uint64_t offset, dies, end;  // in .debug_info
  uint64_t abbrev_offset;
  uint16_t version;
  uint8_t address_size, offset_size;
  uint64_t language;  // 0 if unknown
  size_t table;
  bool compile;
  uint64_t low_pc, stmt_list, str_offsets_base, addr_base, rnglists_base;
} dwarf_unit_t;

typedef struct {
  dwarf_sections_t sections;
  struct {
    dwarf_unit_t *list;
    size_t count, cap;
  } units;  // in order of offset
  struct table *tables;
  size_t table_count;
  // Damaged files can point any number of units at one table. This bounds the bytes read for that. A sound file
  // reads its tables about once.
  uint64_t abbrev_budget;
  bool out_of_memory;
} dwarf_t;

typedef struct {
  uint32_t form;  // 0 if the entry does not have the attribute
  union {
    uint64_t number;
    const char *string;  // of DW_FORM_string
    size_t size;         // of a block
  };
  const uint8_t *block;  // null for what is no block
} value_t;

enum { NAME, LINKAGE_NAME, LOW_PC, HIGH_PC, RANGES, STMT_LIST, CALL_FILE, CALL_LINE, ORIGIN, SPECIFICATION,
       STR_OFFSETS_BASE, ADDR_BASE, RNGLISTS_BASE, LANGUAGE, TYPE, LOCATION, MEMBER_LOCATION, BYTE_SIZE, BIT_SIZE,
       BIT_OFFSET, DATA_BIT_OFFSET, COUNT, LOWER_BOUND, UPPER_BOUND, STRIDE, DECLARATION, EXTERNAL, ARTIFICIAL,
       GNU_VECTOR, GO_KIND, VALUES };

typedef struct {
  uint64_t tag;  // 0 for the entry that ends a list of children
  bool children;
  value_t values[VALUES];
} die_t;

// The bytes of the sections must live as long as the result. Null if there is no memory.
dwarf_t *dwarf_open(const dwarf_sections_t *sections);
void dwarf_close(dwarf_t *d);

// The unit with an entry at this offset in .debug_info, null if there is none.
const dwarf_unit_t *dwarf_unit_at(const dwarf_t *d, uint64_t offset);

// The entries of a unit from this offset on.
cursor_t dwarf_entries(const dwarf_t *d, const dwarf_unit_t *unit, uint64_t from);

// False if this entry and what follows it cannot be read.
bool dwarf_read(dwarf_t *d, const dwarf_unit_t *unit, cursor_t *c, die_t *die);

// Reads the entry at an offset in .debug_info and leaves `c` behind it. False if there is none that can be read.
bool dwarf_read_at(dwarf_t *d, uint64_t offset, const dwarf_unit_t **unit, cursor_t *c, die_t *die);

// What the values mean. False, null or NOWHERE if a value is not of that kind.
bool dwarf_address(const dwarf_t *d, const dwarf_unit_t *unit, value_t v, uint64_t *out);
bool dwarf_indexed_address(const dwarf_t *d, const dwarf_unit_t *unit, uint64_t index, uint64_t *out);
bool dwarf_constant(value_t v, uint64_t *out);
bool dwarf_flag(value_t v);
const char *dwarf_string(const dwarf_t *d, const dwarf_unit_t *unit, value_t v);

// The offset in .debug_info of the entry that is referred to.
uint64_t dwarf_reference(const dwarf_unit_t *unit, value_t v);

// The number at an index of a table that begins at `base` of a section.
bool dwarf_table_entry(bytes_t table, uint64_t base, uint64_t index, unsigned width, uint64_t *out);

#endif
