#include "fields.h"

#include <inttypes.h>
#include <stdio.h>

enum {
  TAG_ARRAY = 0x01, TAG_CLASS = 0x02, TAG_MEMBER = 0x0d, TAG_POINTER = 0x0f, TAG_REFERENCE = 0x10, TAG_STRUCTURE = 0x13,
  TAG_TYPEDEF = 0x16, TAG_UNION = 0x17, TAG_INHERITANCE = 0x1c, TAG_SUBRANGE = 0x21, TAG_CONST = 0x26, TAG_PACKED = 0x2d,
  TAG_VARIABLE = 0x34, TAG_VOLATILE = 0x35, TAG_RESTRICT = 0x37, TAG_SHARED = 0x40, TAG_RVALUE_REFERENCE = 0x42,
  TAG_TEMPLATE_ALIAS = 0x43, TAG_ATOMIC = 0x47, TAG_IMMUTABLE = 0x4b
};
enum { OP_ADDR = 0x03, OP_PLUS_UCONST = 0x23, OP_PIECE = 0x93, OP_ADDRX = 0xa1, OP_GNU_ADDR_INDEX = 0xfb };
enum {
  LANG_ADA83 = 0x03, LANG_COBOL74 = 0x05, LANG_COBOL85, LANG_FORTRAN77, LANG_FORTRAN90, LANG_PASCAL83, LANG_MODULA2,
  LANG_ADA95 = 0x0d, LANG_FORTRAN95, LANG_PLI, LANG_GO = 0x16, LANG_MODULA3, LANG_RUST = 0x1c, LANG_JULIA = 0x1f,
  LANG_FORTRAN03 = 0x22, LANG_FORTRAN08, LANG_FORTRAN18 = 0x2d, LANG_ADA2005, LANG_ADA2012, LANG_OLD_RUST = 0x9000
};
enum { GO_STRUCT = 25 };

// Types can be nested without end in a damaged file. People stop far earlier.
enum { DEEPEST_TYPE = 64, DEEPEST_CLASS = 16, MOST_DIMENSIONS = 8, LONGEST_SYMBOL = 4096 };

// What one search may read, in bytes; each entry counts as a few more, because it may have only one. Entries can
// point at each other in any way. The search for a field reads the members of a few structures.
enum { SEARCH_BUDGET = 1 << 20, ENTRY_COST = 8 };

typedef struct {
  uint64_t start;
  uint64_t size;    // 0 for a whole variable
  uint64_t offset;  // of a piece in its variable
  uint64_t die;
} variable_t;

struct fields {
  dwarf_t *dwarf;
  struct {
    variable_t *list;
    size_t count, cap;
  } variables;  // in order of address
  uint64_t budget;
  bool out_of_memory;
};

// ---- the variables ----

// The compiler may have put several variables into one object. Then an offset follows the address.
static bool read_address(const dwarf_t *d, const dwarf_unit_t *unit, cursor_t *c, uint64_t *out) {
  switch (u8(c)) {
    case OP_ADDR: *out = fixed(c, unit->address_size); break;
    case OP_ADDRX:
    case OP_GNU_ADDR_INDEX:
      if (!dwarf_indexed_address(d, unit, uleb(c), out)) return false;
      break;
    default: return false;
  }
  if (left(c) && *c->at == OP_PLUS_UCONST) {
    u8(c);
    *out = after(*out, uleb(c));
  }
  return !c->bad;
}

// The location is one address, or pieces that each have an address, or none if the compiler has removed them.
static void add_variable(fields_t *f, const dwarf_unit_t *unit, value_t location, uint64_t die) {
  cursor_t c = cursor((bytes_t){location.block, location.size});
  uint64_t offset = 0;
  for (bool first = true; left(&c); first = false) {
    uint64_t address = 0;
    bool present = *c.at != OP_PIECE;
    if (present && !read_address(f->dwarf, unit, &c, &address)) return;
    if (!left(&c)) {
      if (first) PUSH(f, f->variables, (variable_t){.start = address, .die = die});
      return;
    }
    if (u8(&c) != OP_PIECE) return;
    uint64_t size = uleb(&c);
    if (c.bad) return;
    if (present && size) PUSH(f, f->variables, (variable_t){address, size, offset, die});
    offset = after(offset, size);
  }
}

// Whether the variables of a language are described. Rust orders and names its fields in its own way, and the
// others here count the elements of an array from 1.
static bool is_described(uint64_t language) {
  switch (language) {
    case LANG_RUST: case LANG_OLD_RUST:
    case LANG_ADA83: case LANG_ADA95: case LANG_ADA2005: case LANG_ADA2012: case LANG_COBOL74: case LANG_COBOL85:
    case LANG_FORTRAN77: case LANG_FORTRAN90: case LANG_FORTRAN95: case LANG_FORTRAN03: case LANG_FORTRAN08:
    case LANG_FORTRAN18: case LANG_PASCAL83: case LANG_MODULA2: case LANG_MODULA3: case LANG_PLI: case LANG_JULIA:
      return false;
    default: return true;
  }
}

static void collect_unit(fields_t *f, const dwarf_unit_t *unit) {
  cursor_t c = dwarf_entries(f->dwarf, unit, unit->dies);
  const uint8_t *section = f->dwarf->sections.info.data;
  die_t die;
  while (left(&c) && !f->out_of_memory) {
    uint64_t offset = (uint64_t)(c.at - section);
    if (!dwarf_read(f->dwarf, unit, &c, &die)) return;
    if (die.tag == TAG_VARIABLE && die.values[LOCATION].block) add_variable(f, unit, die.values[LOCATION], offset);
  }
}

static int by_address(const void *a, const void *b) {
  const variable_t *x = a, *y = b;
  return (x->start > y->start) - (x->start < y->start);
}

fields_t *fields_open(dwarf_t *dwarf) {
  fields_t *f = calloc(1, sizeof *f);
  if (!f) return NULL;
  f->dwarf = dwarf;
  for (size_t i = 0; i < dwarf->units.count; i++)
    if (is_described(dwarf->units.list[i].language)) collect_unit(f, &dwarf->units.list[i]);
  // One of several descriptions could be missing, and then nobody would notice that they disagree.
  if (f->out_of_memory) f->variables.count = 0;
  if (f->variables.count) qsort(f->variables.list, f->variables.count, sizeof *f->variables.list, by_address);
  return f;
}

void fields_close(fields_t *f) {
  if (!f) return;
  free(f->variables.list);
  free(f);
}

// ---- types ----

typedef struct {
  const dwarf_unit_t *unit;
  die_t die;
  cursor_t below;  // where the reader of its children is
  size_t depth;
} entry_t;

static bool spend(fields_t *f, uint64_t bytes) {
  bool enough = bytes + ENTRY_COST <= f->budget;
  f->budget = enough ? f->budget - bytes - ENTRY_COST : 0;
  return enough;
}

static bool read_entry(fields_t *f, uint64_t offset, entry_t *out) {
  out->depth = 0;
  return dwarf_read_at(f->dwarf, offset, &out->unit, &out->below, &out->die) &&
         spend(f, (uint64_t)(out->below.at - f->dwarf->sections.info.data) - offset);
}

// The next child of an entry. Its tag is 0 behind the last one. False if that cannot be read.
static bool next_child(fields_t *f, entry_t *parent, die_t *out) {
  out->tag = 0;
  if (!parent->die.children) return true;
  for (;;) {
    const uint8_t *start = parent->below.at;
    if (!dwarf_read(f->dwarf, parent->unit, &parent->below, out) || !spend(f, (uint64_t)(parent->below.at - start)))
      return false;
    if (!parent->depth && (!out->tag || !out->children)) return true;
    if (!out->tag) parent->depth--;
    else if (out->children && !parent->depth++) return true;
  }
}

static bool is_structure(uint64_t tag) { return tag == TAG_STRUCTURE || tag == TAG_CLASS; }

// Another name for a type, or the type with a qualifier.
static bool is_alias(uint64_t tag) {
  switch (tag) {
    case TAG_TYPEDEF: case TAG_TEMPLATE_ALIAS: case TAG_CONST: case TAG_VOLATILE: case TAG_RESTRICT: case TAG_ATOMIC:
    case TAG_PACKED: case TAG_SHARED: case TAG_IMMUTABLE: return true;
    default: return false;
  }
}

static uint64_t type_of(const entry_t *e) { return dwarf_reference(e->unit, e->die.values[TYPE]); }

static bool read_type(fields_t *f, uint64_t offset, entry_t *out) {
  for (int step = 0; step < DEEPEST_TYPE; step++) {
    if (!read_entry(f, offset, out)) return false;
    if (!is_alias(out->die.tag)) return true;
    offset = type_of(out);
  }
  return false;
}

// 0 if it does not fit or if there is nothing.
static uint64_t product(uint64_t a, uint64_t b) { return b && a <= UINT64_MAX / b ? a * b : 0; }

// 0 if unknown. That is also the size of an array without elements.
static uint64_t count_of(const die_t *subrange) {
  uint64_t first = 0, last, count;
  value_t lower = subrange->values[LOWER_BOUND];
  if (subrange->values[STRIDE].form || (lower.form && !dwarf_constant(lower, &first)) || first) return 0;
  if (dwarf_constant(subrange->values[COUNT], &count)) return count;
  return dwarf_constant(subrange->values[UPPER_BOUND], &last) ? last + 1 : 0;
}

typedef struct {
  uint64_t count[MOST_DIMENSIONS];
  int dimensions;
  uint64_t total;
} shape_t;

// Compilers describe a vector of truth values like one of bytes, but it has only one bit for each.
static bool may_have_bits(fields_t *f, const entry_t *array) {
  entry_t element;
  uint64_t size;
  return dwarf_flag(array->die.values[GNU_VECTOR]) &&
         !(read_type(f, type_of(array), &element) && dwarf_constant(element.die.values[BYTE_SIZE], &size) && size > 1);
}

static bool read_shape(fields_t *f, entry_t *array, shape_t *out) {
  *out = (shape_t){.total = 1};
  if (array->die.values[STRIDE].form || may_have_bits(f, array)) return false;
  die_t die;
  while (next_child(f, array, &die)) {
    if (!die.tag) return out->dimensions;
    if (die.tag != TAG_SUBRANGE || out->dimensions == MOST_DIMENSIONS) return false;
    uint64_t count = count_of(&die);
    out->count[out->dimensions++] = count;
    out->total = product(out->total, count);
    if (!out->total) return false;
  }
  return false;
}

// 0 if unknown.
static uint64_t size_of(fields_t *f, uint64_t type) {
  uint64_t times = 1, size;
  for (int step = 0; step < DEEPEST_TYPE; step++) {
    entry_t e;
    if (!read_type(f, type, &e)) return 0;
    if (dwarf_constant(e.die.values[BYTE_SIZE], &size)) return product(times, size);
    if (e.die.tag == TAG_POINTER || e.die.tag == TAG_REFERENCE || e.die.tag == TAG_RVALUE_REFERENCE)
      return product(times, e.unit->address_size);
    shape_t shape;
    if (e.die.tag != TAG_ARRAY || !read_shape(f, &e, &shape)) return 0;
    times = product(times, shape.total);
    type = type_of(&e);
  }
  return 0;
}

// ---- members ----

typedef struct {
  uint64_t start, end;  // in bytes from the start of the structure
  uint64_t type;
  const char *name;     // null if it has none
  bool nameable;
  bool inherited;       // it is a base class
} member_t;

static bool constant_or(value_t v, uint64_t otherwise, uint64_t *out) {
  *out = otherwise;
  return !v.form || dwarf_constant(v, out);
}

// Old compilers write an expression that adds a number to the address of the structure.
static bool member_location(const die_t *die, uint64_t *out) {
  value_t v = die->values[MEMBER_LOCATION];
  if (!v.block) return constant_or(v, 0, out);
  cursor_t c = cursor((bytes_t){v.block, v.size});
  if (u8(&c) != OP_PLUS_UCONST) return false;
  *out = uleb(&c);
  return !c.bad && !left(&c);
}

// Before version 4 the bits are counted down from the highest one of the unit that holds them. The number is negative
// for a packed field that goes beyond this unit.
static bool bit_field_start(fields_t *f, const die_t *die, uint64_t type, uint64_t bits, uint64_t *out) {
  if (die->values[DATA_BIT_OFFSET].form) return dwarf_constant(die->values[DATA_BIT_OFFSET], out);
  uint64_t location, unit, above;
  if (!member_location(die, &location) || location > UINT64_MAX / 16) return false;
  *out = 8 * location;
  if (!die->values[BIT_OFFSET].form) return true;
  if (!dwarf_constant(die->values[BIT_OFFSET], &above)) return false;
  if (!dwarf_constant(die->values[BYTE_SIZE], &unit)) unit = size_of(f, type);
  uint64_t end = 8 * unit - above;
  if (unit > 16 || end > 8 * 32 || end < bits) return false;
  *out += end - bits;
  return true;
}

// Finds out which bytes a member or a base class has. False if that cannot be told.
static bool place_member(fields_t *f, const die_t *die, uint64_t before, member_t *m) {
  uint64_t bits, first;
  if (die->values[BIT_SIZE].form) {
    if (!dwarf_constant(die->values[BIT_SIZE], &bits) || !bit_field_start(f, die, m->type, bits, &first)) return false;
    m->start = first / 8;
    m->end = after(first, after(bits, 7)) / 8;
    return true;
  }
  if (die->values[DATA_BIT_OFFSET].form) {
    if (!dwarf_constant(die->values[DATA_BIT_OFFSET], &first) || first % 8) return false;
    m->start = first / 8;
  } else if (!member_location(die, &m->start)) {
    return false;
  }
  m->end = m->start < before ? after(m->start, size_of(f, m->type)) : m->start;
  return true;
}

// Names that belong to the compiler and its library say nothing about the program.
static bool is_reserved(const char *name) {
  return name[0] == '_' && (name[1] == '_' || (name[1] >= 'A' && name[1] <= 'Z'));
}

static bool has_member_at(fields_t *f, uint64_t type, uint64_t offset, uint64_t size, int depth);

// Finds the one member that has all the bytes, by its own name or without one, or the base class that has it. False if
// there is none, or any doubt.
static bool find_member(fields_t *f, entry_t *structure, uint64_t offset, uint64_t size, int depth, member_t *out) {
  uint64_t end = offset + size, whole = 0;
  int members = 0, bases = 0;
  member_t base = {0};
  die_t die;
  if (!dwarf_constant(structure->die.values[BYTE_SIZE], &whole)) return false;
  for (;;) {
    if (!next_child(f, structure, &die)) return false;
    if (!die.tag) break;
    bool inherited = die.tag == TAG_INHERITANCE;
    bool is_static = dwarf_flag(die.values[DECLARATION]) || dwarf_flag(die.values[EXTERNAL]);
    if ((!inherited && die.tag != TAG_MEMBER) || is_static) continue;
    member_t m = {.type = dwarf_reference(structure->unit, die.values[TYPE])};
    if (!place_member(f, &die, end, &m)) {
      // The place of a virtual base class is only known when the program runs. It shares no bytes with the others.
      if (inherited) continue;
      return false;
    }
    if (m.start >= end || m.end <= offset) continue;
    bool holds = m.start <= offset && m.end >= end && !die.values[BIT_SIZE].form;
    if (inherited) {
      // Other things can lie in the unused end of a base class, and an empty one seems to have a byte.
      if (holds && has_member_at(f, m.type, offset - m.start, size, depth)) bases++, base = m, base.inherited = true;
      continue;
    }
    if (!holds || m.end > whole || members++) return false;
    m.name = dwarf_string(f->dwarf, structure->unit, die.values[NAME]);
    bool from_program = m.name && *m.name && !is_reserved(m.name) && !dwarf_flag(die.values[ARTIFICIAL]);
    m.nameable = from_program || !die.values[NAME].form;
    *out = m;
  }
  if (members) return out->nameable;
  *out = base;
  return bases == 1;
}

static bool has_member_at(fields_t *f, uint64_t type, uint64_t offset, uint64_t size, int depth) {
  entry_t e;
  member_t m;
  return depth && read_type(f, type, &e) && is_structure(e.die.tag) && find_member(f, &e, offset, size, depth - 1, &m);
}

// How many things in the class and its base classes have this name. More than one also if that cannot be told.
static int count_named(fields_t *f, uint64_t type, const char *name, int depth) {
  entry_t e;
  die_t die;
  if (!depth || !read_type(f, type, &e) || !(is_structure(e.die.tag) || e.die.tag == TAG_UNION)) return 2;
  for (int found = 0; found < 2;) {
    if (!next_child(f, &e, &die)) return 2;
    if (!die.tag) return found;
    const char *own = dwarf_string(f->dwarf, e.unit, die.values[NAME]);
    if (own) found += !strcmp(own, name);
    else if (die.tag == TAG_INHERITANCE || die.tag == TAG_MEMBER)
      found += count_named(f, dwarf_reference(e.unit, die.values[TYPE]), name, depth - 1);
  }
  return 2;
}

// Whether the last member is an array that has as many elements as the object has room for.
static bool has_open_end(fields_t *f, uint64_t type) {
  entry_t e;
  die_t die;
  uint64_t last = NOWHERE;
  if (!read_type(f, type, &e) || !is_structure(e.die.tag)) return false;
  do {
    if (!next_child(f, &e, &die)) return false;
    if (die.tag == TAG_MEMBER) last = dwarf_reference(e.unit, die.values[TYPE]);
  } while (die.tag);
  return read_type(f, last, &e) && e.die.tag == TAG_ARRAY && !size_of(f, last);
}

// ---- the way to the bytes ----

typedef struct {
  fields_t *fields;
  uint64_t type, offset, size;  // where the bytes are in this type
  bool pointer;                 // the size is not known; then it is 1 here
  bool nameless;                // the type belongs to a member without a name
  uint64_t heir;                // the class that has inherited this one, or NOWHERE
  field_t *out;
  size_t used;
  bool full;
} walk_t;

static bool arrived(const walk_t *w) { return w->pointer && !w->out->rest; }

static void add_text(walk_t *w, const char *before, const char *text, const char *behind) {
  size_t room = sizeof w->out->path - w->used;
  int length = snprintf(w->out->path + w->used, room, "%s%s%s", before, text, behind);
  if (length < 0 || (size_t)length >= room) w->full = true;
  else w->used += (size_t)length;
}

// Go writes its strings, slices, maps and so on as structures. The packages of its library have no dot in the first
// part of their path.
static bool is_own_structure_of_go(const entry_t *e, const char *name) {
  uint64_t kind;
  if (!name || !constant_or(e->die.values[GO_KIND], GO_STRUCT, &kind) || kind != GO_STRUCT) return false;
  if (!strncmp(name, "main.", 5)) return true;
  size_t first = strcspn(name, "/[");
  return name[first] == '/' && memchr(name, '.', first);
}

static bool enter_structure(walk_t *w, entry_t *e) {
  const char *name = dwarf_string(w->fields->dwarf, e->unit, e->die.values[NAME]);
  if (dwarf_flag(e->die.values[DECLARATION]) || (e->unit->language == LANG_GO && !is_own_structure_of_go(e, name)))
    return false;
  member_t m;
  if (!find_member(w->fields, e, w->offset, w->size, DEEPEST_CLASS, &m)) return false;
  if (m.inherited && w->heir == NOWHERE) w->heir = w->type;
  if (m.name) {
    // In C++ the name alone would mean the member of the class that inherits, if it has one of that name, too.
    if (w->heir != NOWHERE && count_named(w->fields, w->heir, m.name, DEEPEST_CLASS) != 1) return false;
    w->heir = NOWHERE;
  }
  w->offset -= m.start;
  w->type = m.type;
  w->nameless = !m.name;
  if (m.name) {
    add_text(w, ".", m.name, "");
    w->out->rest = w->offset;
  }
  return true;
}

// Whether it leads to an element. Else the bytes are a part of the array, or it is not known how it is laid out.
static bool enter_array(walk_t *w, entry_t *e) {
  shape_t shape;
  uint64_t stride[MOST_DIMENSIONS], each = size_of(w->fields, type_of(e));
  if (w->nameless || !read_shape(w->fields, e, &shape)) return false;
  for (int i = shape.dimensions; i-- > 0; each = product(each, shape.count[i])) stride[i] = each;
  if (!each) return false;
  for (int i = 0; i < shape.dimensions && !arrived(w); i++) {
    uint64_t index = w->offset / stride[i], offset = w->offset % stride[i];
    if (index >= shape.count[i] || !within(offset, w->size, stride[i])) return false;
    char number[24];
    snprintf(number, sizeof number, "%" PRIu64, index);
    add_text(w, "[", number, "]");
    w->out->rest = w->offset = offset;
  }
  w->type = type_of(e);
  return !arrived(w);
}

// Goes on as long as one member or element has all the bytes. What cannot be read ends the way like a number does.
static void walk(walk_t *w) {
  for (int level = 0; level < DEEPEST_TYPE && !arrived(w) && !w->full; level++) {
    entry_t e;
    if (!read_type(w->fields, w->type, &e)) return;
    if (is_structure(e.die.tag) ? !enter_structure(w, &e) : e.die.tag != TAG_ARRAY || !enter_array(w, &e)) return;
  }
}

// ---- the interface ----

// Whether the number that begins at `at` in an encoded name begins there, and not earlier. The name of an unnamed
// namespace ends with a digit.
static bool begins_number(const char *symbol, const char *at) {
  static const char unnamed[] = "_GLOBAL__N_1";
  size_t before = (size_t)(at - symbol), length = sizeof unnamed - 1;
  return !strchr("0123456789", at[-1]) || (before >= length && !memcmp(at - length, unnamed, length));
}

// Whether the symbol belongs to a variable with these names. If not, it is an alias with another type, or an object
// that has replaced the variable. GCC numbers the static variables of functions (`calls.0`), clang puts the
// function in front (`step.calls`), and in C++ the length stands before each part (`_ZZ4stepvE5calls`).
static bool is_symbol_of(const char *symbol, const char *linkage, const char *plain) {
  const char *name = linkage && *linkage ? linkage : plain;
  if (!name || !*name || strnlen(symbol, LONGEST_SYMBOL) == LONGEST_SYMBOL) return false;
  size_t length = strlen(name);
  char number[24];
  size_t digits = (size_t)snprintf(number, sizeof number, "%zu", length);
  bool encoded = !strncmp(symbol, "_Z", 2);
  for (const char *at = symbol; (at = strstr(at, name)); at++) {
    size_t before = (size_t)(at - symbol);
    char behind = at[length];
    if ((!before || (at[-1] == '.' && name == plain)) && (!behind || behind == '.' || behind == '@')) return true;
    if (encoded && name == plain && before > digits && !memcmp(at - digits, number, digits) &&
        begins_number(symbol, at - digits)) return true;
  }
  return false;
}

// Compilers number the pieces of a variable that they have taken apart.
static bool has_number(const char *symbol) {
  const char *dot = strrchr(symbol, '.');
  return dot && dot > symbol && dot[1] && !dot[1 + strspn(dot + 1, "0123456789")];
}

// The type and the names of a variable. Some entries leave them to another one that they refer to.
static bool read_variable(fields_t *f, uint64_t die, uint64_t *type, const char **linkage, const char **plain) {
  *linkage = *plain = NULL;
  *type = NOWHERE;
  for (int step = 0; step < DEEPEST_ORIGIN; step++) {
    entry_t e;
    if (!read_entry(f, die, &e)) break;
    if (!is_described(e.unit->language)) return false;
    if (*type == NOWHERE) *type = type_of(&e);
    if (!*linkage) *linkage = dwarf_string(f->dwarf, e.unit, e.die.values[LINKAGE_NAME]);
    if (!*plain) *plain = dwarf_string(f->dwarf, e.unit, e.die.values[NAME]);
    die = dwarf_reference(e.unit, e.die.values[e.die.values[ORIGIN].form ? ORIGIN : SPECIFICATION]);
  }
  return *type != NOWHERE;
}

static bool describe(fields_t *f, const variable_t *v, const memory_t *m, field_t *out) {
  uint64_t type, offset = m->address - m->start, size = m->size ? m->size : 1;
  const char *linkage, *plain;
  *out = (field_t){0};
  if (!read_variable(f, v->die, &type, &linkage, &plain) || !is_symbol_of(m->symbol, linkage, plain)) return false;
  uint64_t known = size_of(f, type);
  if (v->size) {
    if (!has_number(m->symbol) || !within(offset, size, v->size)) return false;
    out->piece = true;
    offset = after(offset, v->offset);
  } else if (known != m->length && (known > m->length || !has_open_end(f, type))) {
    return false;  // an object of another size has replaced the variable
  }
  if (!within(offset, size, known)) return false;
  out->rest = offset;
  walk_t w = {.fields = f, .type = type, .offset = offset, .size = size, .pointer = !m->size, .heir = NOWHERE, .out = out};
  walk(&w);
  return !w.full;
}

static bool same_field(const field_t *a, const field_t *b) {
  return a->piece == b->piece && a->rest == b->rest && !strcmp(a->path, b->path);
}

bool fields_find(fields_t *f, const memory_t *m, field_t *out) {
  const variable_t *list = f->variables.list;
  size_t low = 0, high = f->variables.count;
  while (low < high) {
    size_t middle = low + (high - low) / 2;
    if (list[middle].start < m->start) low = middle + 1;
    else high = middle;
  }
  f->budget = SEARCH_BUDGET;
  bool found = false;
  // Several units can describe one variable. If they disagree, none of them is believed.
  for (; low < f->variables.count && list[low].start == m->start; low++) {
    field_t one;
    if (!describe(f, &list[low], m, &one)) return false;
    if (found && !same_field(&one, out)) return false;
    *out = one;
    found = true;
  }
  return found;
}
