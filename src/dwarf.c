#include "dwarf.h"

enum { TAG_COMPILE_UNIT = 0x11, TAG_PARTIAL_UNIT = 0x3c };
enum { UT_COMPILE = 1, UT_PARTIAL = 3 };
enum {
  AT_LOCATION = 0x02, AT_NAME = 0x03, AT_BYTE_SIZE = 0x0b, AT_BIT_OFFSET = 0x0c, AT_BIT_SIZE = 0x0d,
  AT_STMT_LIST = 0x10, AT_LOW_PC = 0x11, AT_HIGH_PC = 0x12, AT_LANGUAGE = 0x13, AT_LOWER_BOUND = 0x22,
  AT_BIT_STRIDE = 0x2e, AT_UPPER_BOUND = 0x2f, AT_ABSTRACT_ORIGIN = 0x31, AT_ARTIFICIAL = 0x34, AT_COUNT = 0x37,
  AT_DATA_MEMBER_LOCATION = 0x38, AT_DECLARATION = 0x3c, AT_EXTERNAL = 0x3f, AT_SPECIFICATION = 0x47, AT_TYPE = 0x49,
  AT_BYTE_STRIDE = 0x51, AT_RANGES = 0x55, AT_CALL_FILE = 0x58, AT_CALL_LINE = 0x59, AT_DATA_BIT_OFFSET = 0x6b,
  AT_LINKAGE_NAME = 0x6e, AT_STR_OFFSETS_BASE = 0x72, AT_ADDR_BASE = 0x73, AT_RNGLISTS_BASE = 0x74,
  AT_MIPS_LINKAGE_NAME = 0x2007, AT_GNU_VECTOR = 0x2107, AT_GO_KIND = 0x2900
};

// Zero-sized forms let an entry of one byte stand for any number of attributes. Compilers write a few dozen at most.
enum { MOST_ATTRIBUTES = 128 };

typedef struct {
  uint32_t attribute, form;
  uint64_t constant;  // of DW_FORM_implicit_const
} spec_t;

typedef struct {
  uint64_t code, tag;
  bool children;
  size_t first_spec, spec_count;
} abbrev_t;

// One table of .debug_abbrev; several units may use it.
struct table {
  uint64_t offset;
  bool parsed;
  struct {
    abbrev_t *list;
    size_t count, cap;
  } abbrevs;
  struct {
    spec_t *list;
    size_t count, cap;
  } specs;
};

// ---- abbreviations ----

static int by_code(const void *a, const void *b) {
  const abbrev_t *x = a, *y = b;
  return (x->code > y->code) - (x->code < y->code);
}

static void read_table(dwarf_t *d, struct table *table) {
  table->parsed = true;
  bytes_t section = d->sections.abbrev;
  if (table->offset >= section.size) return;
  uint64_t available = section.size - table->offset;
  if (available > d->abbrev_budget) available = d->abbrev_budget;
  cursor_t c = cursor((bytes_t){section.data + table->offset, (size_t)available});
  const uint8_t *start = c.at;
  for (uint64_t code; !d->out_of_memory && (code = uleb(&c)) && !c.bad;) {
    abbrev_t abbrev = {.code = code, .tag = uleb(&c), .first_spec = table->specs.count};
    abbrev.children = u8(&c);
    for (;;) {
      uint64_t attribute = uleb(&c), form = uleb(&c);
      if (c.bad || (!attribute && !form)) break;
      uint64_t constant = form == FORM_IMPLICIT_CONST ? leb(&c, true) : 0;
      if (abbrev.spec_count == MOST_ATTRIBUTES || attribute > UINT32_MAX || form > UINT32_MAX) c.bad = true;
      else if (PUSH(d, table->specs, (spec_t){(uint32_t)attribute, (uint32_t)form, constant})) abbrev.spec_count++;
      else break;
    }
    if (c.bad || d->out_of_memory) break;
    PUSH(d, table->abbrevs, abbrev);
  }
  d->abbrev_budget -= (uint64_t)(c.at - start);
  if (table->abbrevs.count) qsort(table->abbrevs.list, table->abbrevs.count, sizeof *table->abbrevs.list, by_code);
}

static const abbrev_t *find_abbrev(dwarf_t *d, const dwarf_unit_t *unit, uint64_t code) {
  struct table *table = &d->tables[unit->table];
  if (!table->parsed) read_table(d, table);
  const abbrev_t *list = table->abbrevs.list;
  size_t count = table->abbrevs.count;
  // Compilers number the abbreviations from 1 without gaps.
  if (code - 1 < count && list[code - 1].code == code) return &list[code - 1];
  return count ? bsearch(&(abbrev_t){.code = code}, list, count, sizeof *list, by_code) : NULL;
}

// ---- entries ----

static int slot(uint32_t attribute) {
  switch (attribute) {
    case AT_NAME: return NAME;
    case AT_LINKAGE_NAME:
    case AT_MIPS_LINKAGE_NAME: return LINKAGE_NAME;
    case AT_LOW_PC: return LOW_PC;
    case AT_HIGH_PC: return HIGH_PC;
    case AT_RANGES: return RANGES;
    case AT_STMT_LIST: return STMT_LIST;
    case AT_CALL_FILE: return CALL_FILE;
    case AT_CALL_LINE: return CALL_LINE;
    case AT_ABSTRACT_ORIGIN: return ORIGIN;
    case AT_SPECIFICATION: return SPECIFICATION;
    case AT_STR_OFFSETS_BASE: return STR_OFFSETS_BASE;
    case AT_ADDR_BASE: return ADDR_BASE;
    case AT_RNGLISTS_BASE: return RNGLISTS_BASE;
    case AT_LANGUAGE: return LANGUAGE;
    case AT_TYPE: return TYPE;
    case AT_LOCATION: return LOCATION;
    case AT_DATA_MEMBER_LOCATION: return MEMBER_LOCATION;
    case AT_BYTE_SIZE: return BYTE_SIZE;
    case AT_BIT_SIZE: return BIT_SIZE;
    case AT_BIT_OFFSET: return BIT_OFFSET;
    case AT_DATA_BIT_OFFSET: return DATA_BIT_OFFSET;
    case AT_COUNT: return COUNT;
    case AT_LOWER_BOUND: return LOWER_BOUND;
    case AT_UPPER_BOUND: return UPPER_BOUND;
    case AT_BYTE_STRIDE:
    case AT_BIT_STRIDE: return STRIDE;
    case AT_DECLARATION: return DECLARATION;
    case AT_EXTERNAL: return EXTERNAL;
    case AT_ARTIFICIAL: return ARTIFICIAL;
    case AT_GNU_VECTOR: return GNU_VECTOR;
    case AT_GO_KIND: return GO_KIND;
    default: return VALUES;
  }
}

static value_t block(uint32_t form, bytes_t b) { return (value_t){.form = form, .size = b.size, .block = b.data}; }

// An unknown form sets `bad`, because nothing after it can be found.
static value_t read_value(cursor_t *c, const dwarf_unit_t *unit, uint32_t form, uint64_t constant) {
  if (form == FORM_INDIRECT) {
    uint64_t actual = uleb(c);
    // Neither of these two can stand behind DW_FORM_indirect.
    if (actual == FORM_INDIRECT || actual == FORM_IMPLICIT_CONST || actual > UINT32_MAX) c->bad = true;
    form = c->bad ? 0 : (uint32_t)actual;
  }
  value_t v = {.form = form};
  switch (form) {
    case FORM_ADDR: v.number = fixed(c, unit->address_size); break;
    case FORM_DATA1: case FORM_REF1: case FORM_FLAG: case FORM_STRX1: case FORM_ADDRX1: v.number = fixed(c, 1); break;
    case FORM_DATA2: case FORM_REF2: case FORM_STRX2: case FORM_ADDRX2: v.number = fixed(c, 2); break;
    case FORM_STRX3: case FORM_ADDRX3: v.number = fixed(c, 3); break;
    case FORM_DATA4: case FORM_REF4: case FORM_STRX4: case FORM_ADDRX4: case FORM_REF_SUP4: v.number = fixed(c, 4); break;
    case FORM_DATA8: case FORM_REF8: case FORM_REF_SIG8: case FORM_REF_SUP8: v.number = fixed(c, 8); break;
    case FORM_DATA16: take(c, 16); break;
    case FORM_UDATA: case FORM_REF_UDATA: case FORM_STRX: case FORM_ADDRX: case FORM_LOCLISTX: case FORM_RNGLISTX:
    case FORM_GNU_ADDR_INDEX: case FORM_GNU_STR_INDEX: v.number = uleb(c); break;
    case FORM_SDATA: v.number = leb(c, true); break;
    case FORM_STRP: case FORM_LINE_STRP: case FORM_SEC_OFFSET: case FORM_STRP_SUP: case FORM_GNU_REF_ALT:
    case FORM_GNU_STRP_ALT: v.number = fixed(c, unit->offset_size); break;
    // Version 2 gave references into other units the size of an address.
    case FORM_REF_ADDR: v.number = fixed(c, unit->version == 2 ? unit->address_size : unit->offset_size); break;
    case FORM_STRING: v.string = text(c); break;
    case FORM_BLOCK1: return block(form, take(c, u8(c)));
    case FORM_BLOCK2: return block(form, take(c, u16(c)));
    case FORM_BLOCK4: return block(form, take(c, u32(c)));
    case FORM_BLOCK: case FORM_EXPRLOC: return block(form, take(c, uleb(c)));
    case FORM_FLAG_PRESENT: v.number = 1; break;
    case FORM_IMPLICIT_CONST: v.number = constant; break;
    default: c->bad = true;
  }
  return v;
}

bool dwarf_read(dwarf_t *d, const dwarf_unit_t *unit, cursor_t *c, die_t *die) {
  *die = (die_t){0};
  uint64_t code = uleb(c);
  if (c->bad) return false;
  if (!code) return true;
  const abbrev_t *abbrev = find_abbrev(d, unit, code);
  if (!abbrev || !abbrev->tag) return false;
  die->tag = abbrev->tag;
  die->children = abbrev->children;
  const struct table *table = &d->tables[unit->table];
  for (size_t i = 0; i < abbrev->spec_count && !c->bad; i++) {
    const spec_t *spec = &table->specs.list[abbrev->first_spec + i];
    value_t value = read_value(c, unit, spec->form, spec->constant);
    int at = slot(spec->attribute);
    if (at < VALUES) die->values[at] = value;
  }
  return !c->bad;
}

// ---- what the values mean ----

bool dwarf_table_entry(bytes_t table, uint64_t base, uint64_t index, unsigned width, uint64_t *out) {
  if (base > table.size || index >= (table.size - base) / width) return false;
  cursor_t c = cursor((bytes_t){table.data + base + index * width, width});
  *out = fixed(&c, width);
  return true;
}

static bool is_address_index(uint32_t form) {
  return form == FORM_ADDRX || (form >= FORM_ADDRX1 && form <= FORM_ADDRX4);
}

bool dwarf_indexed_address(const dwarf_t *d, const dwarf_unit_t *unit, uint64_t index, uint64_t *out) {
  return unit->addr_base != NOWHERE &&
         dwarf_table_entry(d->sections.addresses, unit->addr_base, index, unit->address_size, out);
}

bool dwarf_address(const dwarf_t *d, const dwarf_unit_t *unit, value_t v, uint64_t *out) {
  if (is_address_index(v.form)) return dwarf_indexed_address(d, unit, v.number, out);
  if (v.form != FORM_ADDR) return false;
  *out = v.number;
  return true;
}

bool dwarf_constant(value_t v, uint64_t *out) {
  switch (v.form) {
    case FORM_DATA1: case FORM_DATA2: case FORM_DATA4: case FORM_DATA8: case FORM_UDATA: case FORM_SDATA:
    case FORM_IMPLICIT_CONST: case FORM_SEC_OFFSET:
      *out = v.number;
      return true;
    default: return false;
  }
}

bool dwarf_flag(value_t v) { return (v.form == FORM_FLAG || v.form == FORM_FLAG_PRESENT) && v.number; }

const char *dwarf_string(const dwarf_t *d, const dwarf_unit_t *unit, value_t v) {
  switch (v.form) {
    case FORM_STRING: return v.string;
    case FORM_STRP: return string_at(d->sections.strings, v.number);
    case FORM_LINE_STRP: return string_at(d->sections.line_strings, v.number);
    case FORM_STRX: case FORM_STRX1: case FORM_STRX2: case FORM_STRX3: case FORM_STRX4: {
      uint64_t offset;
      if (unit->str_offsets_base == NOWHERE ||
          !dwarf_table_entry(d->sections.string_offsets, unit->str_offsets_base, v.number, unit->offset_size, &offset))
        return NULL;
      return string_at(d->sections.strings, offset);
    }
    default: return NULL;
  }
}

uint64_t dwarf_reference(const dwarf_unit_t *unit, value_t v) {
  switch (v.form) {
    case FORM_REF1: case FORM_REF2: case FORM_REF4: case FORM_REF8: case FORM_REF_UDATA:
      return v.number < unit->end - unit->offset ? unit->offset + v.number : NOWHERE;
    case FORM_REF_ADDR: return v.number;
    default: return NOWHERE;
  }
}

// ---- the units ----

// Reads the header of the unit at the cursor and moves past the unit. False for a unit that is not read.
static bool read_unit_header(const dwarf_t *d, cursor_t *c, dwarf_unit_t *unit) {
  *unit = (dwarf_unit_t){.offset = (uint64_t)(c->at - d->sections.info.data), .offset_size = 4};
  uint64_t length = u32(c);
  if (length == 0xffffffff) {
    length = u64(c);
    unit->offset_size = 8;
  } else if (length >= 0xfffffff0) {
    c->bad = true;
  }
  cursor_t header = cursor(take(c, length));
  if (c->bad) return false;
  unit->end = (uint64_t)(c->at - d->sections.info.data);
  unit->version = u16(&header);
  if (unit->version < 2 || unit->version > 5) return false;
  if (unit->version >= 5) {
    uint8_t type = u8(&header);
    if (type != UT_COMPILE && type != UT_PARTIAL) return false;
    unit->address_size = u8(&header);
    unit->abbrev_offset = fixed(&header, unit->offset_size);
  } else {
    unit->abbrev_offset = fixed(&header, unit->offset_size);
    unit->address_size = u8(&header);
  }
  if (header.bad || (unit->address_size != 4 && unit->address_size != 8)) return false;
  unit->dies = (uint64_t)(header.at - d->sections.info.data);
  return true;
}

typedef struct {
  uint64_t offset;
  size_t unit;
} use_t;

static int by_offset(const void *a, const void *b) {
  const use_t *x = a, *y = b;
  return (x->offset > y->offset) - (x->offset < y->offset);
}

static bool share_tables(dwarf_t *d) {
  size_t count = d->units.count;
  if (!count) return true;
  use_t *uses = malloc(count * sizeof *uses);
  d->tables = calloc(count, sizeof *d->tables);
  if (!uses || !d->tables) {
    free(uses);
    return false;
  }
  for (size_t i = 0; i < count; i++) uses[i] = (use_t){d->units.list[i].abbrev_offset, i};
  qsort(uses, count, sizeof *uses, by_offset);
  for (size_t i = 0; i < count; i++) {
    if (!i || uses[i].offset != uses[i - 1].offset) d->tables[d->table_count++].offset = uses[i].offset;
    d->units.list[uses[i].unit].table = d->table_count - 1;
  }
  free(uses);
  return true;
}

cursor_t dwarf_entries(const dwarf_t *d, const dwarf_unit_t *unit, uint64_t from) {
  return cursor((bytes_t){d->sections.info.data + from, (size_t)(unit->end - from)});
}

static uint64_t base_of(value_t v) {
  uint64_t base;
  return dwarf_constant(v, &base) ? base : NOWHERE;
}

static void read_root(dwarf_t *d, size_t index) {
  dwarf_unit_t *unit = &d->units.list[index];
  unit->stmt_list = NO_LINE_PROGRAM;
  unit->str_offsets_base = unit->addr_base = unit->rnglists_base = NOWHERE;
  cursor_t c = dwarf_entries(d, unit, unit->dies);
  die_t die;
  if (!dwarf_read(d, unit, &c, &die) || (die.tag != TAG_COMPILE_UNIT && die.tag != TAG_PARTIAL_UNIT)) return;
  unit->compile = die.tag == TAG_COMPILE_UNIT;
  unit->str_offsets_base = base_of(die.values[STR_OFFSETS_BASE]);
  unit->addr_base = base_of(die.values[ADDR_BASE]);
  unit->rnglists_base = base_of(die.values[RNGLISTS_BASE]);
  if (!dwarf_constant(die.values[LANGUAGE], &unit->language)) unit->language = 0;
  if (!dwarf_constant(die.values[STMT_LIST], &unit->stmt_list)) unit->stmt_list = NO_LINE_PROGRAM;
  if (!dwarf_address(d, unit, die.values[LOW_PC], &unit->low_pc)) unit->low_pc = 0;
}

const dwarf_unit_t *dwarf_unit_at(const dwarf_t *d, uint64_t offset) {
  size_t low = 0, high = d->units.count;
  while (low < high) {
    size_t middle = low + (high - low) / 2;
    if (d->units.list[middle].dies <= offset) low = middle + 1;
    else high = middle;
  }
  return low && offset < d->units.list[low - 1].end ? &d->units.list[low - 1] : NULL;
}

bool dwarf_read_at(dwarf_t *d, uint64_t offset, const dwarf_unit_t **unit, cursor_t *c, die_t *die) {
  *unit = dwarf_unit_at(d, offset);
  if (!*unit) return false;
  *c = dwarf_entries(d, *unit, offset);
  return dwarf_read(d, *unit, c, die) && die->tag;
}

static void index_units(dwarf_t *d) {
  cursor_t c = cursor(d->sections.info);
  while (left(&c) && !c.bad && !d->out_of_memory) {
    dwarf_unit_t unit;
    if (read_unit_header(d, &c, &unit)) PUSH(d, d->units, unit);
  }
  if (!share_tables(d)) {
    d->out_of_memory = true;
    d->units.count = 0;
    return;
  }
  for (size_t i = 0; i < d->units.count; i++) read_root(d, i);
}

// ---- the interface ----

dwarf_t *dwarf_open(const dwarf_sections_t *sections) {
  dwarf_t *d = calloc(1, sizeof *d);
  if (!d) return NULL;
  d->sections = *sections;
  d->abbrev_budget = 2 * (uint64_t)sections->abbrev.size + (1 << 16);
  index_units(d);
  return d;
}

void dwarf_close(dwarf_t *d) {
  if (!d) return;
  for (size_t i = 0; i < d->table_count; i++) {
    free(d->tables[i].abbrevs.list);
    free(d->tables[i].specs.list);
  }
  free(d->tables);
  free(d->units.list);
  free(d);
}
