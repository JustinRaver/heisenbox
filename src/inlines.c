#include "inlines.h"

enum { TAG_COMPILE_UNIT = 0x11, TAG_INLINED_SUBROUTINE = 0x1d, TAG_SUBPROGRAM = 0x2e, TAG_PARTIAL_UNIT = 0x3c };
enum { UT_COMPILE = 1, UT_PARTIAL = 3 };
enum {
  AT_NAME = 0x03, AT_STMT_LIST = 0x10, AT_LOW_PC = 0x11, AT_HIGH_PC = 0x12, AT_ABSTRACT_ORIGIN = 0x31,
  AT_SPECIFICATION = 0x47, AT_RANGES = 0x55, AT_CALL_FILE = 0x58, AT_CALL_LINE = 0x59, AT_LINKAGE_NAME = 0x6e,
  AT_STR_OFFSETS_BASE = 0x72, AT_ADDR_BASE = 0x73, AT_RNGLISTS_BASE = 0x74, AT_MIPS_LINKAGE_NAME = 0x2007
};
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
enum { RLE_END_OF_LIST, RLE_BASE_ADDRESSX, RLE_STARTX_ENDX, RLE_STARTX_LENGTH, RLE_OFFSET_PAIR, RLE_BASE_ADDRESS,
       RLE_START_END, RLE_START_LENGTH };

// Zero-sized forms let an entry of one byte stand for any number of attributes. Compilers write a few dozen at most.
enum { MOST_ATTRIBUTES = 128 };
enum { DEEPEST_ORIGIN = 16 };

#define NOWHERE UINT64_MAX
#define NO_NODE SIZE_MAX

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
typedef struct {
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
} table_t;

typedef struct {
  uint64_t start, end;
  size_t depth, owner;
} range_t;

typedef struct {
  range_t *list;
  size_t count, cap;
} ranges_t;

// A map from addresses to owners as pieces that do not overlap, in order.
typedef struct {
  uint64_t start, end;
  size_t owner;
} piece_t;

typedef struct {
  piece_t *list;
  size_t count, cap;
} pieces_t;

// A function with code, or an inlined one.
typedef struct {
  uint64_t die, call_file, call_line;
  size_t parent;  // the inlined function or function around it, NO_NODE for what was not inlined
  bool inlined, named;
  name_t name;
} node_t;

typedef struct {
  uint64_t offset, dies, end;  // in .debug_info
  uint64_t abbrev_offset;
  uint16_t version;
  uint8_t address_size, offset_size;
  size_t table;
  bool compile, loaded;
  bool complete;  // the unit entry gives the addresses of all its code
  uint64_t low_pc, stmt_list, str_offsets_base, addr_base, rnglists_base;
  struct {
    node_t *list;
    size_t count, cap;
  } nodes;
  pieces_t pieces;  // the owners are nodes
} unit_t;

struct inlines {
  dwarf_t sections;
  const spans_t *code;
  struct {
    unit_t *list;
    size_t count, cap;
  } units;
  table_t *tables;
  size_t table_count;
  ranges_t unit_ranges;  // the owners are units
  pieces_t unit_pieces;
  // Damaged files can point any number of units at one table, and any number of entries at one range list or one
  // long entry. These bound the bytes read for that. A sound file reads its tables and lists about once, and a few
  // short entries for each name.
  uint64_t abbrev_budget, range_budget, name_budget;
  bool indexed, searched_incomplete, out_of_memory;
};

// ---- address maps ----

static int by_range_start(const void *a, const void *b) {
  const range_t *x = a, *y = b;
  return (x->start > y->start) - (x->start < y->start);
}

// Whether range `a` is to be shown rather than `b` where both hold an address.
static bool above(const range_t *ranges, size_t a, size_t b) {
  return ranges[a].depth != ranges[b].depth ? ranges[a].depth > ranges[b].depth : a > b;
}

static void heap_push(const range_t *ranges, size_t *heap, size_t *count, size_t item) {
  size_t i = (*count)++;
  for (; i && above(ranges, item, heap[(i - 1) / 2]); i = (i - 1) / 2) heap[i] = heap[(i - 1) / 2];
  heap[i] = item;
}

static void heap_pop(const range_t *ranges, size_t *heap, size_t *count) {
  size_t item = heap[--*count], i = 0;
  for (size_t child; (child = 2 * i + 1) < *count; i = child) {
    if (child + 1 < *count && above(ranges, heap[child + 1], heap[child])) child++;
    if (!above(ranges, heap[child], item)) break;
    heap[i] = heap[child];
  }
  if (*count) heap[i] = item;
}

// Cuts ranges, which may overlap in any way, into pieces that each belong to the deepest range there.
static void flatten(inlines_t *in, ranges_t *ranges, pieces_t *out) {
  out->count = 0;
  if (!ranges->count) return;
  size_t *heap = malloc(ranges->count * sizeof *heap);
  if (!heap) {
    in->out_of_memory = true;
    return;
  }
  qsort(ranges->list, ranges->count, sizeof *ranges->list, by_range_start);
  const range_t *list = ranges->list;
  size_t next = 0, active = 0;
  uint64_t at = 0;
  while (next < ranges->count || active) {
    if (!active) at = list[next].start;
    while (next < ranges->count && list[next].start <= at) heap_push(list, heap, &active, next++);
    // Ranges that ended below the top one stay until they come up.
    while (active && list[heap[0]].end <= at) heap_pop(list, heap, &active);
    if (!active) continue;
    uint64_t end = list[heap[0]].end;
    if (next < ranges->count && list[next].start < end) end = list[next].start;
    size_t owner = list[heap[0]].owner;
    piece_t *last = out->count ? &out->list[out->count - 1] : NULL;
    if (last && last->owner == owner && last->end == at) last->end = end;
    else if (!PUSH(in, *out, (piece_t){at, end, owner})) break;
    at = end;
  }
  free(heap);
}

static const piece_t *piece_at(const pieces_t *pieces, uint64_t address) {
  size_t low = 0, high = pieces->count;
  while (low < high) {
    size_t middle = low + (high - low) / 2;
    if (pieces->list[middle].start <= address) low = middle + 1;
    else high = middle;
  }
  return low && address < pieces->list[low - 1].end ? &pieces->list[low - 1] : NULL;
}

// ---- abbreviations ----

static int by_code(const void *a, const void *b) {
  const abbrev_t *x = a, *y = b;
  return (x->code > y->code) - (x->code < y->code);
}

static void read_table(inlines_t *in, table_t *table) {
  table->parsed = true;
  bytes_t section = in->sections.abbrev;
  if (table->offset >= section.size) return;
  uint64_t available = section.size - table->offset;
  if (available > in->abbrev_budget) available = in->abbrev_budget;
  cursor_t c = cursor((bytes_t){section.data + table->offset, (size_t)available});
  const uint8_t *start = c.at;
  for (uint64_t code; !in->out_of_memory && (code = uleb(&c)) && !c.bad;) {
    abbrev_t abbrev = {.code = code, .tag = uleb(&c), .first_spec = table->specs.count};
    abbrev.children = u8(&c);
    for (;;) {
      uint64_t attribute = uleb(&c), form = uleb(&c);
      if (c.bad || (!attribute && !form)) break;
      uint64_t constant = form == FORM_IMPLICIT_CONST ? leb(&c, true) : 0;
      if (abbrev.spec_count == MOST_ATTRIBUTES || attribute > UINT32_MAX || form > UINT32_MAX) c.bad = true;
      else if (PUSH(in, table->specs, (spec_t){(uint32_t)attribute, (uint32_t)form, constant})) abbrev.spec_count++;
      else break;
    }
    if (c.bad || in->out_of_memory) break;
    PUSH(in, table->abbrevs, abbrev);
  }
  in->abbrev_budget -= (uint64_t)(c.at - start);
  if (table->abbrevs.count) qsort(table->abbrevs.list, table->abbrevs.count, sizeof *table->abbrevs.list, by_code);
}

static const abbrev_t *find_abbrev(inlines_t *in, const unit_t *unit, uint64_t code) {
  table_t *table = &in->tables[unit->table];
  if (!table->parsed) read_table(in, table);
  const abbrev_t *list = table->abbrevs.list;
  size_t count = table->abbrevs.count;
  // Compilers number the abbreviations from 1 without gaps.
  if (code - 1 < count && list[code - 1].code == code) return &list[code - 1];
  return count ? bsearch(&(abbrev_t){.code = code}, list, count, sizeof *list, by_code) : NULL;
}

// ---- entries ----

typedef struct {
  uint32_t form;  // 0 if the entry does not have the attribute
  uint64_t number;
  const char *string;  // only for DW_FORM_string
} value_t;

enum { NAME, LINKAGE_NAME, LOW_PC, HIGH_PC, RANGES, STMT_LIST, CALL_FILE, CALL_LINE, ORIGIN, SPECIFICATION,
       STR_OFFSETS_BASE, ADDR_BASE, RNGLISTS_BASE, VALUES };

typedef struct {
  uint64_t tag;  // 0 for the entry that ends a list of children
  bool children;
  value_t values[VALUES];
} die_t;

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
    default: return VALUES;
  }
}

// An unknown form sets `bad`, because nothing after it can be found.
static value_t read_value(cursor_t *c, const unit_t *unit, uint32_t form, uint64_t constant) {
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
    case FORM_BLOCK1: take(c, u8(c)); break;
    case FORM_BLOCK2: take(c, u16(c)); break;
    case FORM_BLOCK4: take(c, u32(c)); break;
    case FORM_BLOCK: case FORM_EXPRLOC: take(c, uleb(c)); break;
    case FORM_FLAG_PRESENT: break;
    case FORM_IMPLICIT_CONST: v.number = constant; break;
    default: c->bad = true;
  }
  return v;
}

// False if this entry and what follows it cannot be read.
static bool read_die(inlines_t *in, const unit_t *unit, cursor_t *c, die_t *die) {
  *die = (die_t){0};
  uint64_t code = uleb(c);
  if (c->bad) return false;
  if (!code) return true;
  const abbrev_t *abbrev = find_abbrev(in, unit, code);
  if (!abbrev || !abbrev->tag) return false;
  die->tag = abbrev->tag;
  die->children = abbrev->children;
  const table_t *table = &in->tables[unit->table];
  for (size_t i = 0; i < abbrev->spec_count && !c->bad; i++) {
    const spec_t *spec = &table->specs.list[abbrev->first_spec + i];
    value_t value = read_value(c, unit, spec->form, spec->constant);
    int at = slot(spec->attribute);
    if (at < VALUES) die->values[at] = value;
  }
  return !c->bad;
}

// ---- what the values mean ----

static bool table_entry(bytes_t table, uint64_t base, uint64_t index, unsigned width, uint64_t *out) {
  if (base > table.size || index >= (table.size - base) / width) return false;
  cursor_t c = cursor((bytes_t){table.data + base + index * width, width});
  *out = fixed(&c, width);
  return true;
}

static bool is_address_index(uint32_t form) {
  return form == FORM_ADDRX || (form >= FORM_ADDRX1 && form <= FORM_ADDRX4);
}

static bool indexed_address(const inlines_t *in, const unit_t *unit, uint64_t index, uint64_t *out) {
  return unit->addr_base != NOWHERE &&
         table_entry(in->sections.addresses, unit->addr_base, index, unit->address_size, out);
}

static bool address_of(const inlines_t *in, const unit_t *unit, value_t v, uint64_t *out) {
  if (is_address_index(v.form)) return indexed_address(in, unit, v.number, out);
  if (v.form != FORM_ADDR) return false;
  *out = v.number;
  return true;
}

static bool constant_of(value_t v, uint64_t *out) {
  switch (v.form) {
    case FORM_DATA1: case FORM_DATA2: case FORM_DATA4: case FORM_DATA8: case FORM_UDATA: case FORM_SDATA:
    case FORM_IMPLICIT_CONST: case FORM_SEC_OFFSET:
      *out = v.number;
      return true;
    default: return false;
  }
}

static const char *string_of(const inlines_t *in, const unit_t *unit, value_t v) {
  switch (v.form) {
    case FORM_STRING: return v.string;
    case FORM_STRP: return string_at(in->sections.strings, v.number);
    case FORM_LINE_STRP: return string_at(in->sections.line_strings, v.number);
    case FORM_STRX: case FORM_STRX1: case FORM_STRX2: case FORM_STRX3: case FORM_STRX4: {
      uint64_t offset;
      if (unit->str_offsets_base == NOWHERE ||
          !table_entry(in->sections.string_offsets, unit->str_offsets_base, v.number, unit->offset_size, &offset))
        return NULL;
      return string_at(in->sections.strings, offset);
    }
    default: return NULL;
  }
}

// The offset in .debug_info of the entry that is referred to.
static uint64_t reference_of(const unit_t *unit, value_t v) {
  switch (v.form) {
    case FORM_REF1: case FORM_REF2: case FORM_REF4: case FORM_REF8: case FORM_REF_UDATA:
      return v.number < unit->end - unit->offset ? unit->offset + v.number : NOWHERE;
    case FORM_REF_ADDR: return v.number;
    default: return NOWHERE;
  }
}

// ---- range lists ----

typedef struct {
  inlines_t *in;
  ranges_t *out;
  size_t depth, owner;
} sink_t;

// The linker leaves the ranges of code it has removed, with addresses that are no longer code.
static void add_range(const sink_t *sink, uint64_t start, uint64_t end) {
  if (start >= end || !spans_find(sink->in->code, start)) return;
  PUSH(sink->in, *sink->out, (range_t){start, end, sink->depth, sink->owner});
}

static void old_range_list(const sink_t *sink, const unit_t *unit, cursor_t *c) {
  uint64_t base = unit->low_pc, largest = unit->address_size == 8 ? UINT64_MAX : UINT32_MAX;
  while (!c->bad && !sink->in->out_of_memory) {
    uint64_t start = fixed(c, unit->address_size), end = fixed(c, unit->address_size);
    if (c->bad || (!start && !end)) return;
    if (start == largest) base = end;
    else add_range(sink, after(base, start), after(base, end));
  }
}

static void range_list(const sink_t *sink, const unit_t *unit, cursor_t *c) {
  const inlines_t *in = sink->in;
  uint64_t base = unit->low_pc, start, end;
  while (!c->bad && !sink->in->out_of_memory) {
    switch (u8(c)) {
      case RLE_BASE_ADDRESSX:
        if (!indexed_address(in, unit, uleb(c), &base)) return;
        break;
      case RLE_STARTX_ENDX: {
        uint64_t first = uleb(c), second = uleb(c);
        if (indexed_address(in, unit, first, &start) && indexed_address(in, unit, second, &end))
          add_range(sink, start, end);
        break;
      }
      case RLE_STARTX_LENGTH: {
        uint64_t index = uleb(c), length = uleb(c);
        if (indexed_address(in, unit, index, &start)) add_range(sink, start, after(start, length));
        break;
      }
      case RLE_OFFSET_PAIR:
        start = uleb(c), end = uleb(c);
        add_range(sink, after(base, start), after(base, end));
        break;
      case RLE_BASE_ADDRESS: base = fixed(c, unit->address_size); break;
      case RLE_START_END:
        start = fixed(c, unit->address_size), end = fixed(c, unit->address_size);
        add_range(sink, start, end);
        break;
      case RLE_START_LENGTH:
        start = fixed(c, unit->address_size);
        add_range(sink, start, after(start, uleb(c)));
        break;
      default: return;  // the end of the list, or a kind of entry that is not known
    }
  }
}

// The addresses of an entry: a list of ranges, or one range from DW_AT_low_pc to DW_AT_high_pc.
static void add_ranges(const sink_t *sink, const unit_t *unit, const die_t *die) {
  inlines_t *in = sink->in;
  value_t ranges = die->values[RANGES], high = die->values[HIGH_PC];
  if (!ranges.form) {
    uint64_t start, end, length;
    if (!address_of(in, unit, die->values[LOW_PC], &start)) return;
    if (address_of(in, unit, high, &end)) add_range(sink, start, end);
    else if (constant_of(high, &length)) add_range(sink, start, after(start, length));
    return;
  }
  bool new_form = unit->version >= 5;
  bytes_t section = new_form ? in->sections.range_lists : in->sections.ranges;
  uint64_t offset, relative;
  if (ranges.form == FORM_RNGLISTX) {
    if (unit->rnglists_base == NOWHERE ||
        !table_entry(section, unit->rnglists_base, ranges.number, unit->offset_size, &relative))
      return;
    offset = after(unit->rnglists_base, relative);
  } else if (!constant_of(ranges, &offset)) {
    return;
  }
  if (offset >= section.size) return;
  uint64_t available = section.size - offset;
  if (available > in->range_budget) available = in->range_budget;
  cursor_t c = cursor((bytes_t){section.data + offset, (size_t)available});
  const uint8_t *start = c.at;
  if (new_form) range_list(sink, unit, &c);
  else old_range_list(sink, unit, &c);
  in->range_budget -= (uint64_t)(c.at - start);
}

// ---- the units ----

// Reads the header of the unit at the cursor and moves past the unit. False for a unit that is not read.
static bool read_unit_header(const inlines_t *in, cursor_t *c, unit_t *unit) {
  *unit = (unit_t){.offset = (uint64_t)(c->at - in->sections.info.data), .offset_size = 4};
  uint64_t length = u32(c);
  if (length == 0xffffffff) {
    length = u64(c);
    unit->offset_size = 8;
  } else if (length >= 0xfffffff0) {
    c->bad = true;
  }
  cursor_t header = cursor(take(c, length));
  if (c->bad) return false;
  unit->end = (uint64_t)(c->at - in->sections.info.data);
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
  unit->dies = (uint64_t)(header.at - in->sections.info.data);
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

static bool share_tables(inlines_t *in) {
  size_t count = in->units.count;
  if (!count) return true;
  use_t *uses = malloc(count * sizeof *uses);
  in->tables = calloc(count, sizeof *in->tables);
  if (!uses || !in->tables) {
    free(uses);
    return false;
  }
  for (size_t i = 0; i < count; i++) uses[i] = (use_t){in->units.list[i].abbrev_offset, i};
  qsort(uses, count, sizeof *uses, by_offset);
  for (size_t i = 0; i < count; i++) {
    if (!i || uses[i].offset != uses[i - 1].offset) in->tables[in->table_count++].offset = uses[i].offset;
    in->units.list[uses[i].unit].table = in->table_count - 1;
  }
  free(uses);
  return true;
}

static cursor_t entries(const inlines_t *in, const unit_t *unit, uint64_t from) {
  return cursor((bytes_t){in->sections.info.data + from, (size_t)(unit->end - from)});
}

static uint64_t base_of(value_t v) {
  uint64_t base;
  return constant_of(v, &base) ? base : NOWHERE;
}

static void read_root(inlines_t *in, size_t index) {
  unit_t *unit = &in->units.list[index];
  unit->stmt_list = NO_LINE_PROGRAM;
  unit->str_offsets_base = unit->addr_base = unit->rnglists_base = NOWHERE;
  cursor_t c = entries(in, unit, unit->dies);
  die_t die;
  if (!read_die(in, unit, &c, &die) || (die.tag != TAG_COMPILE_UNIT && die.tag != TAG_PARTIAL_UNIT)) return;
  unit->compile = die.tag == TAG_COMPILE_UNIT;
  unit->str_offsets_base = base_of(die.values[STR_OFFSETS_BASE]);
  unit->addr_base = base_of(die.values[ADDR_BASE]);
  unit->rnglists_base = base_of(die.values[RNGLISTS_BASE]);
  if (!constant_of(die.values[STMT_LIST], &unit->stmt_list)) unit->stmt_list = NO_LINE_PROGRAM;
  if (!address_of(in, unit, die.values[LOW_PC], &unit->low_pc)) unit->low_pc = 0;
  if (!unit->compile) return;
  // Version 2 has no lists of ranges, so one range there need not hold all the code of a unit.
  unit->complete = die.values[RANGES].form || (die.values[HIGH_PC].form && unit->version > 2);
  add_ranges(&(sink_t){in, &in->unit_ranges, 0, index}, unit, &die);
}

static void index_units(inlines_t *in) {
  in->indexed = true;
  cursor_t c = cursor(in->sections.info);
  while (left(&c) && !c.bad && !in->out_of_memory) {
    unit_t unit;
    if (read_unit_header(in, &c, &unit)) PUSH(in, in->units, unit);
  }
  if (!share_tables(in)) {
    in->out_of_memory = true;
    in->units.count = 0;
    return;
  }
  for (size_t i = 0; i < in->units.count; i++) read_root(in, i);
  flatten(in, &in->unit_ranges, &in->unit_pieces);
}

typedef struct {
  size_t *list;
  size_t count, cap;
} ancestors_t;

// Adds the node for a function or an inlined function, and its ranges. Returns the node that
// holds the entry's children.
static size_t add_function(inlines_t *in, unit_t *unit, const die_t *die, uint64_t offset, size_t enclosing,
                           size_t depth, ranges_t *ranges) {
  bool inlined = die->tag == TAG_INLINED_SUBROUTINE;
  node_t node = {.die = offset, .parent = inlined ? enclosing : NO_NODE, .inlined = inlined};
  if (!constant_of(die->values[CALL_FILE], &node.call_file)) node.call_file = UINT64_MAX;
  if (!constant_of(die->values[CALL_LINE], &node.call_line)) node.call_line = 0;
  size_t index = unit->nodes.count, before = ranges->count;
  add_ranges(&(sink_t){in, ranges, depth, index}, unit, die);
  // A function without code is a declaration or the model of its inlined copies.
  if (!inlined && ranges->count == before) return NO_NODE;
  if (!PUSH(in, unit->nodes, node)) {
    ranges->count = before;
    return NO_NODE;
  }
  return index;
}

// Reads all entries of a unit. The tree is walked with a list of its own, however deep it is.
static void load_unit(inlines_t *in, unit_t *unit, ranges_t *ranges) {
  unit->loaded = true;
  cursor_t c = entries(in, unit, unit->dies);
  ancestors_t outer = {0};
  size_t enclosing = NO_NODE;
  die_t die;
  while (left(&c) && !in->out_of_memory) {
    uint64_t offset = (uint64_t)(c.at - in->sections.info.data);
    if (!read_die(in, unit, &c, &die)) break;
    if (!die.tag) {
      if (outer.count) enclosing = outer.list[--outer.count];
      continue;
    }
    size_t inside = enclosing;
    if (die.tag == TAG_SUBPROGRAM || die.tag == TAG_INLINED_SUBROUTINE)
      inside = add_function(in, unit, &die, offset, enclosing, outer.count, ranges);
    if (die.children) {
      if (!PUSH(in, outer, enclosing)) break;
      enclosing = inside;
    }
  }
  free(outer.list);
  flatten(in, ranges, &unit->pieces);
}

// Reads the units whose entry does not give all their addresses, so that their functions say which they are.
static void search_incomplete(inlines_t *in) {
  in->searched_incomplete = true;
  ranges_t ranges = {0};
  for (size_t i = 0; i < in->units.count && !in->out_of_memory; i++) {
    unit_t *unit = &in->units.list[i];
    if (!unit->compile || unit->complete) continue;
    ranges.count = 0;
    if (!unit->loaded) load_unit(in, unit, &ranges);
    for (size_t j = 0; j < unit->pieces.count; j++)
      PUSH(in, in->unit_ranges, (range_t){unit->pieces.list[j].start, unit->pieces.list[j].end, 0, i});
  }
  free(ranges.list);
  flatten(in, &in->unit_ranges, &in->unit_pieces);
}

// ---- names ----

static const unit_t *unit_holding(const inlines_t *in, uint64_t offset) {
  size_t low = 0, high = in->units.count;
  while (low < high) {
    size_t middle = low + (high - low) / 2;
    if (in->units.list[middle].dies <= offset) low = middle + 1;
    else high = middle;
  }
  return low && offset < in->units.list[low - 1].end ? &in->units.list[low - 1] : NULL;
}

// A linkage name anywhere along the references goes before a plain name.
static void find_name(inlines_t *in, node_t *node) {
  node->named = true;
  const char *plain = NULL;
  uint64_t at = node->die;
  for (int step = 0; step < DEEPEST_ORIGIN; step++) {
    const unit_t *unit = unit_holding(in, at);
    if (!unit) break;
    cursor_t c = entries(in, unit, at);
    if (left(&c) > in->name_budget) c.end = c.at + in->name_budget;
    const uint8_t *start = c.at;
    die_t die;
    bool read = read_die(in, unit, &c, &die);
    in->name_budget -= (uint64_t)(c.bad ? c.end - start : c.at - start);
    if (!read || !die.tag) break;
    const char *linkage = string_of(in, unit, die.values[LINKAGE_NAME]);
    if (linkage && *linkage) {
      node->name = (name_t){.raw = linkage};
      return;
    }
    if (!plain) plain = string_of(in, unit, die.values[NAME]);
    at = reference_of(unit, die.values[die.values[ORIGIN].form ? ORIGIN : SPECIFICATION]);
  }
  // GCC gives this name and no other one to the function of a lambda.
  if (plain && !strcmp(plain, "operator()")) plain = "{lambda}";
  node->name = (name_t){.raw = plain, .pretty = (char *)plain};
}

// ---- the interface ----

inlines_t *inlines_open(const dwarf_t *sections, const spans_t *code) {
  inlines_t *in = calloc(1, sizeof *in);
  if (!in) return NULL;
  in->sections = *sections;
  in->code = code;
  in->abbrev_budget = 2 * (uint64_t)sections->abbrev.size + (1 << 16);
  in->range_budget = 4 * ((uint64_t)sections->ranges.size + sections->range_lists.size) + (1 << 16);
  in->name_budget = 32 * (uint64_t)sections->info.size + (1 << 16);
  return in;
}

void inlines_close(inlines_t *in) {
  if (!in) return;
  for (size_t i = 0; i < in->units.count; i++) {
    unit_t *unit = &in->units.list[i];
    for (size_t j = 0; j < unit->nodes.count; j++) free_name(&unit->nodes.list[j].name);
    free(unit->nodes.list);
    free(unit->pieces.list);
  }
  for (size_t i = 0; i < in->table_count; i++) {
    free(in->tables[i].abbrevs.list);
    free(in->tables[i].specs.list);
  }
  free(in->tables);
  free(in->units.list);
  free(in->unit_ranges.list);
  free(in->unit_pieces.list);
  free(in);
}

static bool show(inlines_t *in, size_t unit_index, size_t index, inlined_t *out) {
  unit_t *unit = &in->units.list[unit_index];
  if (index == NO_NODE || !unit->nodes.list[index].inlined) return false;
  node_t *node = &unit->nodes.list[index];
  if (!node->named) find_name(in, node);
  *out = (inlined_t){&node->name, unit->stmt_list, node->call_file, node->call_line, unit_index, index};
  return true;
}

bool inlines_find(inlines_t *in, uint64_t address, inlined_t *out) {
  if (!in->indexed) index_units(in);
  const piece_t *piece = piece_at(&in->unit_pieces, address);
  if (!piece && !in->searched_incomplete) {
    search_incomplete(in);
    piece = piece_at(&in->unit_pieces, address);
  }
  if (!piece) return false;
  size_t index = piece->owner;
  unit_t *unit = &in->units.list[index];
  if (!unit->loaded) {
    ranges_t ranges = {0};
    load_unit(in, unit, &ranges);
    free(ranges.list);
  }
  const piece_t *function = piece_at(&unit->pieces, address);
  return function && show(in, index, function->owner, out);
}

bool inlines_outer(inlines_t *in, inlined_t *frame) {
  return show(in, frame->unit, in->units.list[frame->unit].nodes.list[frame->node].parent, frame);
}
