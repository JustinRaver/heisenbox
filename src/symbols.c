// strnlen is POSIX, which glibc hides under -std=c23.
#define _DEFAULT_SOURCE

#include "symbols.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

enum { ELF_HEADER = 64, SEGMENT_HEADER = 56, SECTION_HEADER = 64, SYMBOL_ENTRY = 24 };
enum { PT_LOAD = 1, PN_XNUM = 0xffff };
enum { SHT_SYMTAB = 2, SHT_STRTAB = 3, SHT_NOBITS = 8, SHT_DYNSYM = 11 };
enum { SHF_ALLOC = 0x2, SHF_EXECINSTR = 0x4, SHF_COMPRESSED = 0x800 };
enum { SHN_UNDEF = 0, SHN_LORESERVE = 0xff00, SHN_XINDEX = 0xffff };
enum { STB_LOCAL = 0, STT_OBJECT = 1, STT_FUNC = 2, STT_GNU_IFUNC = 10 };
enum { LNS_COPY = 1, LNS_ADVANCE_PC, LNS_ADVANCE_LINE, LNS_SET_FILE, LNS_CONST_ADD_PC = 8, LNS_FIXED_ADVANCE_PC };
enum { LNE_END_SEQUENCE = 1, LNE_SET_ADDRESS, LNE_DEFINE_FILE };
enum { LNCT_PATH = 1, LNCT_DIRECTORY_INDEX };
enum {
  FORM_DATA2 = 0x05, FORM_DATA4 = 0x06, FORM_DATA8 = 0x07, FORM_STRING = 0x08, FORM_BLOCK = 0x09,
  FORM_DATA1 = 0x0b, FORM_STRP = 0x0e, FORM_UDATA = 0x0f, FORM_DATA16 = 0x1e, FORM_LINE_STRP = 0x1f
};

#define NO_FILE SIZE_MAX
#define LONGEST_PATH 4096
#define LONGEST_MANGLED 4096
#define DEEPEST_TYPE 32

typedef struct {
  const uint8_t *data;
  size_t size;
} bytes_t;

// An address range. `cover` is the span up to this one, in order of start, that reaches furthest.
typedef struct {
  uint64_t start, end;
  size_t cover, item;
} span_t;

typedef struct {
  span_t *list;
  size_t count, cap;
} spans_t;

typedef struct {
  const char *raw;
  char *pretty;  // made at the first lookup; the same as `raw` if there is nothing to demangle
} name_t;

typedef struct {
  name_t *list;
  size_t count, cap;
} names_t;

typedef struct {
  const char *comp_dir, *dir, *name;  // the first two may be null
  char *path;
} source_t;

typedef struct {
  uint64_t address;
  size_t file;
  uint32_t line;
} row_t;

typedef struct {
  size_t first, count;
} sequence_t;

typedef struct {
  uint64_t offset, address, size;
} segment_t;

struct symbols {
  bytes_t file;
  uint64_t section_table, section_count;
  segment_t *segments;
  size_t segment_count, segment_cap;
  spans_t code, functions, objects, lines;
  names_t function_names, object_names;
  struct {
    source_t *list;
    size_t count, cap;
  } sources;
  struct {
    row_t *list;
    size_t count, cap;
  } rows;
  struct {
    sequence_t *list;
    size_t count, cap;
  } sequences;
  bytes_t strings, line_strings;
  bool out_of_memory;
};

// Makes room for one more element. False if there is no memory, which makes symbols_open fail.
static bool grow(symbols_t *s, void *list, size_t count, size_t *cap, size_t each) {
  if (count < *cap) return true;
  size_t bigger = *cap ? *cap * 2 : 64;
  void *old;
  memcpy(&old, list, sizeof old);
  void *grown = bigger <= SIZE_MAX / each ? realloc(old, bigger * each) : NULL;
  if (!grown) {
    s->out_of_memory = true;
    return false;
  }
  memcpy(list, &grown, sizeof grown);
  *cap = bigger;
  return true;
}

#define PUSH(s, array, ...)                                                                       \
  (grow((s), &(array).list, (array).count, &(array).cap, sizeof *(array).list)                    \
       ? ((array).list[(array).count++] = (__VA_ARGS__), true)                                    \
       : false)

// ---- reading bytes ----

static bool within(uint64_t offset, uint64_t length, uint64_t size) { return offset <= size && length <= size - offset; }

typedef struct {
  const uint8_t *at, *end;
  bool bad;  // something did not fit; everything read since then is 0
} cursor_t;

static cursor_t cursor(bytes_t b) { return (cursor_t){.at = b.data, .end = b.data ? b.data + b.size : NULL}; }

static size_t left(const cursor_t *c) { return (size_t)(c->end - c->at); }

static bytes_t take(cursor_t *c, uint64_t length) {
  if (c->bad || length > left(c)) {
    c->bad = true;
    c->at = c->end;
    return (bytes_t){0};
  }
  bytes_t b = {c->at, (size_t)length};
  c->at += length;
  return b;
}

static uint64_t fixed(cursor_t *c, unsigned width) {
  bytes_t b = take(c, width);
  uint64_t value = 0;
  for (size_t i = b.size; i-- > 0;) value = value << 8 | b.data[i];
  return value;
}

static uint8_t u8(cursor_t *c) { return (uint8_t)fixed(c, 1); }
static uint16_t u16(cursor_t *c) { return (uint16_t)fixed(c, 2); }
static uint32_t u32(cursor_t *c) { return (uint32_t)fixed(c, 4); }
static uint64_t u64(cursor_t *c) { return fixed(c, 8); }

static uint64_t leb(cursor_t *c, bool with_sign) {
  uint64_t value = 0;
  unsigned shift = 0;
  uint8_t byte;
  do {
    byte = u8(c);
    if (shift < 64) value |= (uint64_t)(byte & 0x7f) << shift, shift += 7;
  } while (byte & 0x80);
  if (with_sign && shift < 64 && byte & 0x40) value |= ~(uint64_t)0 << shift;
  return value;
}

static uint64_t uleb(cursor_t *c) { return leb(c, false); }

static const char *text(cursor_t *c) {
  const uint8_t *nul = c->bad || !left(c) ? NULL : memchr(c->at, 0, left(c));
  if (!nul) {
    c->bad = true;
    c->at = c->end;
    return "";
  }
  return (const char *)take(c, (uint64_t)(nul - c->at) + 1).data;
}

// Cuts a table of strings after its last terminator, so that every offset below the size starts a whole string.
static bytes_t string_table(bytes_t b) {
  while (b.size && b.data[b.size - 1]) b.size--;
  return b;
}

static const char *string_at(bytes_t table, uint64_t offset) {
  return offset < table.size ? (const char *)table.data + offset : NULL;
}

// ---- the parts of the ELF file ----

typedef struct {
  uint32_t name, type, link, info;
  uint64_t flags, address, offset, size, entry_size;
} section_t;

static bool section_header(const symbols_t *s, uint64_t index, section_t *out) {
  if (s->section_table > s->file.size || index >= (s->file.size - s->section_table) / SECTION_HEADER) return false;
  cursor_t c = cursor((bytes_t){s->file.data + s->section_table + index * SECTION_HEADER, SECTION_HEADER});
  *out = (section_t){.name = u32(&c), .type = u32(&c)};
  out->flags = u64(&c);
  out->address = u64(&c);
  out->offset = u64(&c);
  out->size = u64(&c);
  out->link = u32(&c);
  out->info = u32(&c);
  u64(&c);
  out->entry_size = u64(&c);
  return true;
}

static bytes_t contents(const symbols_t *s, const section_t *section) {
  if (section->type == SHT_NOBITS || section->flags & SHF_COMPRESSED) return (bytes_t){0};
  if (!within(section->offset, section->size, s->file.size)) return (bytes_t){0};
  return (bytes_t){s->file.data + section->offset, (size_t)section->size};
}

static void read_segments(symbols_t *s, uint64_t table, uint64_t count) {
  for (uint64_t i = 0; i < count && table <= s->file.size && i < (s->file.size - table) / SEGMENT_HEADER; i++) {
    cursor_t c = cursor((bytes_t){s->file.data + table + i * SEGMENT_HEADER, SEGMENT_HEADER});
    if (u32(&c) != PT_LOAD) continue;
    u32(&c);
    segment_t segment = {.offset = u64(&c), .address = u64(&c)};
    u64(&c);
    segment.size = u64(&c);
    if (!grow(s, &s->segments, s->segment_count, &s->segment_cap, sizeof *s->segments)) return;
    s->segments[s->segment_count++] = segment;
  }
}

// ---- address ranges ----

static uint64_t after(uint64_t start, uint64_t length) {
  return length > UINT64_MAX - start ? UINT64_MAX : start + length;
}

static int by_start(const void *a, const void *b) {
  const span_t *x = a, *y = b;
  if (x->start != y->start) return x->start < y->start ? -1 : 1;
  if (x->end != y->end) return x->end > y->end ? -1 : 1;
  return (x->item > y->item) - (x->item < y->item);
}

static void spans_index(spans_t *spans) {
  if (!spans->count) return;
  qsort(spans->list, spans->count, sizeof *spans->list, by_start);
  size_t furthest = 0;
  for (size_t i = 0; i < spans->count; i++) {
    if (spans->list[i].end > spans->list[furthest].end) furthest = i;
    spans->list[i].cover = furthest;
  }
}

// The span that starts last among those not above the address, or, if that one has ended, one that still reaches it.
static const span_t *spans_find(const spans_t *spans, uint64_t address) {
  size_t low = 0, high = spans->count;
  while (low < high) {
    size_t middle = low + (high - low) / 2;
    if (spans->list[middle].start <= address) low = middle + 1;
    else high = middle;
  }
  if (!low) return NULL;
  const span_t *last = &spans->list[low - 1];
  if (address < last->end) return last;
  const span_t *cover = &spans->list[last->cover];
  return address < cover->end ? cover : NULL;
}

// ---- symbols ----

typedef struct {
  uint64_t address, size;
  uint32_t section;
  bool local;
  size_t order;
  const char *name;
} candidate_t;

typedef struct {
  candidate_t *list;
  size_t count, cap;
} candidates_t;

// Sorts by place; among the names of one place the one to show comes first.
static int by_place(const void *a, const void *b) {
  const candidate_t *x = a, *y = b;
  if (x->section != y->section) return x->section < y->section ? -1 : 1;
  if (x->address != y->address) return x->address < y->address ? -1 : 1;
  if (x->local != y->local) return x->local - y->local;
  if (!x->size != !y->size) return !x->size - !y->size;
  return (x->order > y->order) - (x->order < y->order);
}

static bool mapping_symbol(const char *name) { return name[0] == '$' && (name[1] == 'x' || name[1] == 'd'); }

// Leaves one candidate per place, with the largest size any of its names has.
static void merge_aliases(candidates_t *all) {
  if (all->count) qsort(all->list, all->count, sizeof *all->list, by_place);
  size_t kept = 0;
  for (size_t i = 0; i < all->count; i++) {
    candidate_t *last = kept ? &all->list[kept - 1] : NULL;
    if (last && last->section == all->list[i].section && last->address == all->list[i].address) {
      if (all->list[i].size > last->size) last->size = all->list[i].size;
    } else {
      all->list[kept++] = all->list[i];
    }
  }
  all->count = kept;
}

static void add_span(symbols_t *s, spans_t *spans, names_t *names, const candidate_t *c, uint64_t end) {
  if (PUSH(s, *names, (name_t){.raw = c->name}))
    PUSH(s, *spans, (span_t){.start = c->address, .end = end, .item = names->count - 1});
}

// A function without a size reaches up to the next one of its section.
static uint64_t function_end(const symbols_t *s, const candidates_t *all, size_t i) {
  const candidate_t *c = &all->list[i];
  if (c->size) return after(c->address, c->size);
  section_t section;
  uint64_t end = c->section < SHN_LORESERVE && section_header(s, c->section, &section)
                     ? after(section.address, section.size)
                     : c->address;
  if (i + 1 < all->count && all->list[i + 1].section == c->section && all->list[i + 1].address < end)
    end = all->list[i + 1].address;
  return end;
}

static void collect_symbols(symbols_t *s, bytes_t table, bytes_t strings, candidates_t *functions,
                            candidates_t *objects) {
  cursor_t c = cursor(table);
  for (size_t order = 0; left(&c) >= SYMBOL_ENTRY; order++) {
    uint32_t name_offset = u32(&c);
    uint8_t info = u8(&c);
    u8(&c);
    uint16_t section = u16(&c);
    uint64_t address = u64(&c), size = u64(&c);
    int type = info & 0xf;
    const char *name = string_at(strings, name_offset);
    if (!name || !*name || mapping_symbol(name)) continue;
    if (section == SHN_UNDEF || (section >= SHN_LORESERVE && section != SHN_XINDEX)) continue;
    candidate_t candidate = {address, size, section, info >> 4 == STB_LOCAL, order, name};
    if (type == STT_FUNC || type == STT_GNU_IFUNC) PUSH(s, *functions, candidate);
    else if (type == STT_OBJECT && size) PUSH(s, *objects, candidate);
  }
}

static void read_symbols(symbols_t *s) {
  section_t section, chosen = {0};
  for (uint64_t i = 0; i < s->section_count && section_header(s, i, &section); i++)
    if (section.type == SHT_SYMTAB || (section.type == SHT_DYNSYM && chosen.type != SHT_SYMTAB)) chosen = section;
  section_t strings;
  if (!chosen.type || chosen.entry_size != SYMBOL_ENTRY) return;
  if (!section_header(s, chosen.link, &strings) || strings.type != SHT_STRTAB) return;

  candidates_t functions = {0}, objects = {0};
  collect_symbols(s, contents(s, &chosen), string_table(contents(s, &strings)), &functions, &objects);
  merge_aliases(&functions);
  merge_aliases(&objects);
  for (size_t i = 0; i < functions.count; i++)
    add_span(s, &s->functions, &s->function_names, &functions.list[i], function_end(s, &functions, i));
  for (size_t i = 0; i < objects.count; i++)
    add_span(s, &s->objects, &s->object_names, &objects.list[i], after(objects.list[i].address, objects.list[i].size));
  free(functions.list);
  free(objects.list);
  spans_index(&s->functions);
  spans_index(&s->objects);
}

// ---- line programs ----

typedef struct {
  const char **list;
  size_t count, cap;
} directories_t;

typedef struct {
  uint16_t version;
  uint8_t min_length, max_operations, line_range, opcode_base;
  int8_t line_base;
  const uint8_t *operand_counts;
  directories_t directories;
  size_t first_source;
} unit_t;

typedef struct {
  uint64_t address, operation;
  uint64_t file;
  uint32_t line;
  size_t first_row;
} registers_t;

static bool absolute(const char *path) { return path[0] == '/'; }

static void add_source(symbols_t *s, const unit_t *unit, const char *name, uint64_t directory) {
  source_t source = {.name = name};
  // Before version 5 directory 0 is the compilation directory, which the line table does not name.
  uint64_t index = unit->version >= 5 ? directory : directory - 1;
  if ((unit->version >= 5 || directory) && index < unit->directories.count) {
    source.dir = unit->directories.list[index];
    if (unit->version >= 5 && index && !absolute(source.dir)) source.comp_dir = unit->directories.list[0];
  }
  PUSH(s, s->sources, source);
}

static void read_old_tables(symbols_t *s, cursor_t *c, unit_t *unit) {
  for (const char *dir; *(dir = text(c));)
    if (!PUSH(s, unit->directories, dir)) return;
  for (const char *name; *(name = text(c));) {
    uint64_t directory = uleb(c);
    uleb(c);
    uleb(c);
    add_source(s, unit, name, directory);
  }
}

typedef struct {
  const char *path;
  uint64_t directory;
} entry_t;

static void read_field(const symbols_t *s, cursor_t *c, uint64_t content, uint64_t form, entry_t *entry) {
  const char *string = NULL;
  uint64_t number = 0;
  switch (form) {
    case FORM_STRING: string = text(c); break;
    case FORM_STRP: string = string_at(s->strings, u32(c)); break;
    case FORM_LINE_STRP: string = string_at(s->line_strings, u32(c)); break;
    case FORM_UDATA: number = uleb(c); break;
    case FORM_DATA1: number = u8(c); break;
    case FORM_DATA2: number = u16(c); break;
    case FORM_DATA4: number = u32(c); break;
    case FORM_DATA8: number = u64(c); break;
    case FORM_DATA16: take(c, 16); break;
    case FORM_BLOCK: take(c, uleb(c)); break;
    default: c->bad = true;
  }
  if (content == LNCT_PATH) {
    if (!string) c->bad = true;
    entry->path = string;
  } else if (content == LNCT_DIRECTORY_INDEX) {
    entry->directory = number;
  }
}

// The directories or the files of a version 5 header: a description of the fields, then the entries.
static void read_entries(symbols_t *s, cursor_t *c, unit_t *unit, bool files) {
  uint8_t fields = u8(c);
  cursor_t format = *c;
  for (unsigned i = 0; i < 2u * fields; i++) uleb(c);
  uint64_t count = uleb(c);
  // Entries without fields would take no bytes, and then nothing would bound their number.
  if (!fields && count) c->bad = true;
  for (uint64_t i = 0; i < count && !c->bad && !s->out_of_memory; i++) {
    cursor_t field = format;
    entry_t entry = {0};
    for (unsigned j = 0; j < fields; j++) {
      uint64_t content = uleb(&field), form = uleb(&field);
      read_field(s, c, content, form, &entry);
    }
    if (c->bad || !entry.path) c->bad = true;
    else if (files) add_source(s, unit, entry.path, entry.directory);
    else PUSH(s, unit->directories, entry.path);
  }
}

// Reads the header and leaves `program` at the first instruction.
static bool read_header(symbols_t *s, cursor_t *program, unit_t *unit) {
  unit->version = u16(program);
  if (unit->version < 2 || unit->version > 5) return false;
  if (unit->version >= 5) u16(program);  // address and segment selector sizes
  uint64_t length = u32(program);
  cursor_t c = cursor(take(program, length));
  unit->min_length = u8(&c);
  unit->max_operations = unit->version >= 4 ? u8(&c) : 1;
  u8(&c);  // default is_stmt
  unit->line_base = (int8_t)u8(&c);
  unit->line_range = u8(&c);
  unit->opcode_base = u8(&c);
  if (!unit->line_range || !unit->opcode_base || !unit->max_operations) return false;
  unit->operand_counts = take(&c, unit->opcode_base - 1u).data;
  unit->first_source = s->sources.count;
  if (unit->version >= 5) {
    read_entries(s, &c, unit, false);
    read_entries(s, &c, unit, true);
  } else {
    read_old_tables(s, &c, unit);
  }
  return !c.bad && !program->bad;
}

static void add_row(symbols_t *s, const unit_t *unit, const registers_t *r) {
  // Version 5 counts files from 0, the older ones from 1.
  uint64_t index = unit->version >= 5 ? r->file : r->file - 1;
  size_t file = index < s->sources.count - unit->first_source ? unit->first_source + (size_t)index : NO_FILE;
  PUSH(s, s->rows, (row_t){r->address, file, r->line});
}

// Keeps the rows since the last sequence if they describe a range of code. The linker leaves the rows of code it
// has removed, with addresses that are no longer code.
static void end_sequence(symbols_t *s, const registers_t *r) {
  size_t first = r->first_row, count = s->rows.count - first;
  const row_t *rows = s->rows.list;
  bool usable = count && rows[first + count - 1].address <= r->address && rows[first].address < r->address &&
                spans_find(&s->code, rows[first].address);
  for (size_t i = 1; usable && i < count; i++) usable = rows[first + i - 1].address <= rows[first + i].address;
  if (usable && PUSH(s, s->sequences, (sequence_t){first, count}))
    PUSH(s, s->lines, (span_t){.start = rows[first].address, .end = r->address, .item = s->sequences.count - 1});
  else s->rows.count = first;
}

static void advance(const unit_t *unit, registers_t *r, uint64_t operations) {
  uint64_t total = r->operation + operations;
  r->address += unit->min_length * (total / unit->max_operations);
  r->operation = total % unit->max_operations;
}

static void start_sequence(const symbols_t *s, registers_t *r) {
  *r = (registers_t){.file = 1, .line = 1, .first_row = s->rows.count};
}

static void extended_opcode(symbols_t *s, cursor_t *c, const unit_t *unit, registers_t *r) {
  cursor_t operands = cursor(take(c, uleb(c)));
  switch (u8(&operands)) {
    case LNE_END_SEQUENCE:
      end_sequence(s, r);
      start_sequence(s, r);
      break;
    case LNE_SET_ADDRESS:
      r->address = fixed(&operands, left(&operands) == 4 ? 4 : 8);
      r->operation = 0;
      break;
    case LNE_DEFINE_FILE: {
      const char *name = text(&operands);
      uint64_t directory = uleb(&operands);
      if (!operands.bad) add_source(s, unit, name, directory);
      break;
    }
  }
  if (operands.bad) c->bad = true;
}

static void standard_opcode(cursor_t *c, const unit_t *unit, registers_t *r, uint8_t opcode) {
  switch (opcode) {
    case LNS_ADVANCE_PC: advance(unit, r, uleb(c)); break;
    case LNS_ADVANCE_LINE: r->line += (uint32_t)leb(c, true); break;
    case LNS_SET_FILE: r->file = uleb(c); break;
    case LNS_CONST_ADD_PC: advance(unit, r, (255u - unit->opcode_base) / unit->line_range); break;
    case LNS_FIXED_ADVANCE_PC:
      r->address += u16(c);
      r->operation = 0;
      break;
    default:
      for (unsigned i = 0; i < unit->operand_counts[opcode - 1]; i++) uleb(c);
  }
}

static void run_program(symbols_t *s, cursor_t c, const unit_t *unit) {
  registers_t r;
  start_sequence(s, &r);
  while (left(&c) && !c.bad && !s->out_of_memory) {
    uint8_t opcode = u8(&c);
    if (opcode >= unit->opcode_base) {
      unsigned adjusted = opcode - unit->opcode_base;
      advance(unit, &r, adjusted / unit->line_range);
      r.line += (uint32_t)(unit->line_base + (int)(adjusted % unit->line_range));
      add_row(s, unit, &r);
    } else if (!opcode) {
      extended_opcode(s, &c, unit, &r);
    } else if (opcode == LNS_COPY) {
      add_row(s, unit, &r);
    } else {
      standard_opcode(&c, unit, &r, opcode);
    }
  }
  s->rows.count = r.first_row;  // a sequence that never ended covers no known range
}

static void read_lines(symbols_t *s, bytes_t section) {
  cursor_t c = cursor(section);
  while (left(&c) && !c.bad && !s->out_of_memory) {
    uint64_t length = u32(&c);
    if (length == 0xffffffff) {
      take(&c, u64(&c));  // 64-bit DWARF is not read
      continue;
    }
    if (length >= 0xfffffff0) return;
    cursor_t program = cursor(take(&c, length));
    unit_t unit = {0};
    if (read_header(s, &program, &unit)) run_program(s, program, &unit);
    free(unit.directories.list);
  }
}

static void read_sections(symbols_t *s, uint64_t names_index) {
  section_t section, names_section;
  bytes_t names = {0}, lines = {0};
  if (section_header(s, names_index, &names_section)) names = string_table(contents(s, &names_section));
  for (uint64_t i = 0; i < s->section_count && section_header(s, i, &section); i++) {
    if (section.flags & SHF_ALLOC && section.flags & SHF_EXECINSTR)
      PUSH(s, s->code, (span_t){.start = section.address, .end = after(section.address, section.size)});
    const char *name = string_at(names, section.name);
    if (!name) continue;
    if (!strcmp(name, ".debug_line")) lines = contents(s, &section);
    else if (!strcmp(name, ".debug_str")) s->strings = string_table(contents(s, &section));
    else if (!strcmp(name, ".debug_line_str")) s->line_strings = string_table(contents(s, &section));
  }
  spans_index(&s->code);
  read_symbols(s);
  read_lines(s, lines);
  spans_index(&s->lines);
}

// ---- demangling ----

typedef struct {
  const char *at, *end;
  char out[2 * LONGEST_MANGLED];
  size_t length;
  int depth;
  bool rust;
} demangler_t;

static char peek(const demangler_t *d) { return d->at < d->end ? *d->at : 0; }

static bool eat(demangler_t *d, char c) {
  if (peek(d) != c) return false;
  d->at++;
  return true;
}

static bool digit(char c) { return c >= '0' && c <= '9'; }

static bool one_of(char c, const char *set) { return c && strchr(set, c); }

static bool emit(demangler_t *d, const char *piece, size_t length) {
  if (length >= sizeof d->out - d->length) return false;
  memcpy(d->out + d->length, piece, length);
  d->length += length;
  d->out[d->length] = 0;
  return true;
}

static bool source_name(demangler_t *d, const char **name, size_t *length) {
  size_t n = 0;
  if (!digit(peek(d))) return false;
  while (digit(peek(d))) {
    n = n * 10 + (size_t)(*d->at++ - '0');
    if (n > (size_t)(d->end - d->at)) return false;
  }
  if (!n) return false;
  *name = d->at;
  *length = n;
  d->at += n;
  return true;
}

// A name as written in the source: compilers give the nameless namespace a name of their own.
static bool emit_name(demangler_t *d, const char *name, size_t length) {
  if (length > 10 && !memcmp(name, "_GLOBAL__N", 10)) return emit(d, "(anonymous namespace)", 21);
  return emit(d, name, length);
}

static bool skip_source_name(demangler_t *d) {
  const char *name;
  size_t length;
  return source_name(d, &name, &length);
}

static bool skip_abi_tags(demangler_t *d) {
  while (eat(d, 'B'))
    if (!skip_source_name(d)) return false;
  return true;
}

static bool skip_type(demangler_t *d);
static bool nested_name(demangler_t *d, bool write);

static bool skip_template_argument(demangler_t *d) {
  if (peek(d) == 'X') return false;  // expressions are not understood
  if (eat(d, 'L')) {
    if (peek(d) == '_' || !skip_type(d)) return false;
    while (peek(d) && peek(d) != 'E') d->at++;
    return eat(d, 'E');
  }
  if (eat(d, 'J')) {
    if (++d->depth > DEEPEST_TYPE) return false;
    while (!eat(d, 'E'))
      if (!skip_template_argument(d)) return false;
    d->depth--;
    return true;
  }
  return skip_type(d);
}

static bool skip_template_arguments(demangler_t *d) {
  if (!eat(d, 'I') || ++d->depth > DEEPEST_TYPE) return false;
  while (!eat(d, 'E'))
    if (!skip_template_argument(d)) return false;
  d->depth--;
  return true;
}

static bool skip_optional_arguments(demangler_t *d) { return peek(d) != 'I' || skip_template_arguments(d); }

// S_, S<number>_, or one of the abbreviations for names of the standard library.
static bool skip_substitution(demangler_t *d) {
  if (!eat(d, 'S')) return false;
  if (eat(d, 't')) return !digit(peek(d)) || (skip_source_name(d) && skip_abi_tags(d));
  if (one_of(peek(d), "absiod")) {
    d->at++;
    return true;
  }
  while (digit(peek(d)) || (peek(d) >= 'A' && peek(d) <= 'Z')) d->at++;
  return eat(d, '_');
}

static bool skip_template_parameter(demangler_t *d) {
  if (!eat(d, 'T')) return false;
  while (digit(peek(d))) d->at++;
  return eat(d, '_');
}

static bool skip_function_type(demangler_t *d) {
  eat(d, 'Y');
  while (!eat(d, 'E')) {
    if ((peek(d) == 'R' || peek(d) == 'O') && d->end - d->at > 1 && d->at[1] == 'E') d->at++;
    else if (!skip_type(d)) return false;
  }
  return true;
}

static bool skip_extended_type(demangler_t *d) {
  if (eat(d, 'p') || eat(d, 'o')) return skip_type(d);  // pack expansion, noexcept function
  if (!one_of(peek(d), "adefhisucn")) return false;
  d->at++;
  return true;
}

static bool skip_type_here(demangler_t *d) {
  char c = peek(d);
  if (digit(c)) return skip_source_name(d) && skip_abi_tags(d) && skip_optional_arguments(d);
  if (c == 'S') return skip_substitution(d) && skip_optional_arguments(d);
  if (c == 'T') return skip_template_parameter(d) && skip_optional_arguments(d);
  if (c == 'N') return nested_name(d, false);
  if (!c) return false;
  d->at++;
  if (one_of(c, "vwbcahstijlmxynofdegz")) return true;
  if (one_of(c, "rVKPROCG")) return skip_type(d);
  if (c == 'D') return skip_extended_type(d);
  if (c == 'F') return skip_function_type(d);
  if (c == 'M') return skip_type(d) && skip_type(d);
  if (c == 'u') return skip_source_name(d) && skip_optional_arguments(d);
  if (c != 'A') return false;
  while (digit(peek(d))) d->at++;
  return eat(d, '_') && skip_type(d);
}

static bool skip_type(demangler_t *d) {
  if (++d->depth > DEEPEST_TYPE) return false;
  bool understood = skip_type_here(d);
  d->depth--;
  return understood;
}

static bool rust_hash(const char *name, size_t length) {
  if (length != 17 || name[0] != 'h') return false;
  for (size_t i = 1; i < length; i++)
    if (!one_of(name[i], "0123456789abcdef")) return false;
  return true;
}

// N [qualifiers] component... E. Nested names inside template arguments are only skipped.
static bool nested_name(demangler_t *d, bool write) {
  if (!eat(d, 'N')) return false;
  while (one_of(peek(d), "rVK")) d->at++;
  if (!eat(d, 'R')) eat(d, 'O');
  const char *last = NULL;
  size_t last_length = 0, components = 0;
  bool finished = false;  // after a constructor or destructor
  while (!eat(d, 'E')) {
    char c = peek(d);
    if (c == 'I') {
      if (!components || !skip_template_arguments(d) || (write && !emit(d, "<...>", 5))) return false;
      continue;
    }
    if (c == 'B') {
      if (!skip_abi_tags(d)) return false;
      continue;
    }
    if (finished) return false;
    eat(d, 'L');
    c = peek(d);
    if (write && components && !emit(d, "::", 2)) return false;
    if (digit(c)) {
      if (!source_name(d, &last, &last_length)) return false;
      if (write && components && peek(d) == 'E' && rust_hash(last, last_length)) {
        d->rust = true;
        d->out[d->length -= 2] = 0;
      } else if (write && !emit_name(d, last, last_length)) {
        return false;
      }
    } else if (c == 'C' || c == 'D') {
      d->at++;
      if (!write || !last || !one_of(peek(d), c == 'C' ? "123" : "012")) return false;
      d->at++;
      if ((c == 'D' && !emit(d, "~", 1)) || !emit(d, last, last_length)) return false;
      finished = true;
    } else if (!components && c == 'S' && d->end - d->at > 1 && d->at[1] == 't') {
      d->at += 2;
      if (write && !emit(d, "std", 3)) return false;
    } else if (!components && !write && (c == 'S' || c == 'T')) {
      if (!(c == 'S' ? skip_substitution(d) : skip_template_parameter(d))) return false;
    } else {
      return false;
    }
    components++;
  }
  return components > 0;
}

// The legacy scheme of Rust writes the characters that C++ names cannot have as $..$ and "::" as "..".
static bool unescape_rust(char *name) {
  static const struct {
    const char *code;
    char means;
  } escapes[] = {{"$SP$", '@'}, {"$BP$", '*'}, {"$RF$", '&'}, {"$LT$", '<'},   {"$GT$", '>'},
                 {"$LP$", '('}, {"$RP$", ')'}, {"$C$", ','},  {"$u20$", ' '},  {"$u22$", '"'},
                 {"$u27$", '\''}, {"$u2b$", '+'}, {"$u3b$", ';'}, {"$u3d$", '='}, {"$u5b$", '['},
                 {"$u5d$", ']'}, {"$u7b$", '{'}, {"$u7d$", '}'}, {"$u7e$", '~'}};
  char *to = name;
  for (const char *from = name; *from;) {
    bool starts_component = from == name || (from - name >= 2 && from[-1] == ':' && from[-2] == ':');
    if (starts_component && from[0] == '_' && from[1] == '$') from++;
    if (from[0] == '.' && from[1] == '.') {
      *to++ = ':', *to++ = ':', from += 2;
    } else if (*from == '$') {
      size_t i = 0, count = sizeof escapes / sizeof *escapes;
      while (i < count && strncmp(from, escapes[i].code, strlen(escapes[i].code))) i++;
      if (i == count) return false;
      *to++ = escapes[i].means;
      from += strlen(escapes[i].code);
    } else {
      *to++ = *from++;
    }
  }
  *to = 0;
  return true;
}

static bool unqualified_name(demangler_t *d) {
  if (d->end - d->at > 1 && d->at[0] == 'S' && d->at[1] == 't') {
    d->at += 2;
    if (!emit(d, "std::", 5)) return false;
  }
  eat(d, 'L');
  const char *name;
  size_t length;
  if (!source_name(d, &name, &length) || !emit_name(d, name, length) || !skip_abi_tags(d)) return false;
  return peek(d) != 'I' || (skip_template_arguments(d) && emit(d, "<...>", 5));
}

// Writes the demangled name into d->out. False if the name is not fully understood.
static bool demangle(demangler_t *d, const char *name) {
  size_t length = strnlen(name, LONGEST_MANGLED + 1);
  if (length > LONGEST_MANGLED || length < 3 || name[0] != '_' || name[1] != 'Z') return false;
  d->at = name + 2;
  d->end = name + length;
  d->length = 0;
  d->depth = 0;
  d->rust = false;
  if (!(peek(d) == 'N' ? nested_name(d, true) : unqualified_name(d))) return false;
  return !d->rust || unescape_rust(d->out);
}

static const char *pretty_name(name_t *name) {
  if (!name->pretty) {
    demangler_t d;
    name->pretty = demangle(&d, name->raw) ? strdup(d.out) : (char *)name->raw;
  }
  return name->pretty;
}

// ---- the interface ----

symbols_t *symbols_open(const void *data, size_t size) {
  if (!data || size < ELF_HEADER || memcmp(data, "\177ELF\2\1", 6)) return NULL;
  symbols_t *s = calloc(1, sizeof *s);
  if (!s) return NULL;
  s->file = (bytes_t){data, size};
  cursor_t c = cursor((bytes_t){s->file.data + 32, ELF_HEADER - 32});
  uint64_t segment_table = u64(&c);
  s->section_table = u64(&c);
  u32(&c);
  u16(&c);
  u16(&c);
  uint64_t segment_count = u16(&c);
  u16(&c);
  s->section_count = u16(&c);
  uint64_t names_index = u16(&c);
  // Numbers too large for the header are kept in the first section.
  section_t first;
  if (!s->section_table || !section_header(s, 0, &first)) {
    s->section_count = 0;
  } else {
    if (!s->section_count) s->section_count = first.size;
    if (names_index == SHN_XINDEX) names_index = first.link;
    if (segment_count == PN_XNUM) segment_count = first.info;
  }
  read_segments(s, segment_table, segment_count);
  if (s->section_count) read_sections(s, names_index);
  if (s->out_of_memory) {
    symbols_close(s);
    return NULL;
  }
  return s;
}

static void free_names(names_t *names) {
  for (size_t i = 0; i < names->count; i++)
    if (names->list[i].pretty != names->list[i].raw) free(names->list[i].pretty);
  free(names->list);
}

void symbols_close(symbols_t *s) {
  if (!s) return;
  for (size_t i = 0; i < s->sources.count; i++) free(s->sources.list[i].path);
  free_names(&s->function_names);
  free_names(&s->object_names);
  free(s->sources.list);
  free(s->rows.list);
  free(s->sequences.list);
  free(s->segments);
  free(s->code.list);
  free(s->functions.list);
  free(s->objects.list);
  free(s->lines.list);
  free(s);
}

bool symbols_address(const symbols_t *s, uint64_t file_offset, uint64_t *address) {
  for (size_t i = 0; i < s->segment_count; i++) {
    const segment_t *segment = &s->segments[i];
    if (file_offset < segment->offset || file_offset - segment->offset >= segment->size) continue;
    *address = segment->address + (file_offset - segment->offset);
    return true;
  }
  return false;
}

static const char *source_path(source_t *source) {
  if (source->path) return source->path;
  const char *parts[] = {source->comp_dir, source->dir, source->name};
  char path[LONGEST_PATH];
  size_t length = 0;
  for (int i = 0; i < 3; i++) {
    if (!parts[i] || !*parts[i]) continue;
    if (absolute(parts[i])) length = 0;
    size_t part = strnlen(parts[i], sizeof path);
    if (part + 2 > sizeof path - length) return NULL;
    if (length && path[length - 1] != '/') path[length++] = '/';
    memcpy(path + length, parts[i], part);
    length += part;
  }
  path[length] = 0;
  return source->path = strdup(path);
}

static void find_line(const symbols_t *s, uint64_t address, place_t *out) {
  const span_t *span = spans_find(&s->lines, address);
  if (!span) return;
  const sequence_t *sequence = &s->sequences.list[span->item];
  const row_t *rows = s->rows.list + sequence->first;
  size_t low = 0, high = sequence->count;
  while (low < high) {
    size_t middle = low + (high - low) / 2;
    if (rows[middle].address <= address) low = middle + 1;
    else high = middle;
  }
  const row_t *row = &rows[low - 1];
  if (!row->line || row->line > INT_MAX || row->file == NO_FILE) return;
  out->file = source_path(&s->sources.list[row->file]);
  if (out->file) out->line = (int)row->line;
}

bool symbols_place(const symbols_t *s, uint64_t address, place_t *out) {
  *out = (place_t){0};
  const span_t *function = spans_find(&s->functions, address);
  if (function) {
    out->function = pretty_name(&s->function_names.list[function->item]);
    if (out->function) out->function_offset = address - function->start;
  }
  find_line(s, address, out);
  return out->function || out->file;
}

bool symbols_object(const symbols_t *s, uint64_t address, const char **name, uint64_t *offset, uint64_t *size) {
  const span_t *object = spans_find(&s->objects, address);
  if (!object) return false;
  const char *found = pretty_name(&s->object_names.list[object->item]);
  if (!found) return false;
  *name = found;
  *offset = address - object->start;
  *size = object->end - object->start;
  return true;
}
