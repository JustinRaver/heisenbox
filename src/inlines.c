#include "inlines.h"

enum { TAG_INLINED_SUBROUTINE = 0x1d, TAG_SUBPROGRAM = 0x2e };
enum { RLE_END_OF_LIST, RLE_BASE_ADDRESSX, RLE_STARTX_ENDX, RLE_STARTX_LENGTH, RLE_OFFSET_PAIR, RLE_BASE_ADDRESS,
       RLE_START_END, RLE_START_LENGTH };

#define NO_NODE SIZE_MAX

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

// The functions of a unit.
typedef struct {
  bool loaded;
  bool complete;  // the unit entry gives the addresses of all its code
  struct {
    node_t *list;
    size_t count, cap;
  } nodes;
  pieces_t pieces;  // the owners are nodes
} functions_t;

struct inlines {
  dwarf_t *dwarf;
  const spans_t *code;
  functions_t *functions;  // one element for each unit
  ranges_t unit_ranges;  // the owners are units
  pieces_t unit_pieces;
  // Damaged files can point any number of entries at one range list or one long entry. These bound the bytes read
  // for that. A sound file reads its lists about once, and a few short entries for each name.
  uint64_t range_budget, name_budget;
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

static void old_range_list(const sink_t *sink, const dwarf_unit_t *unit, cursor_t *c) {
  uint64_t base = unit->low_pc, largest = unit->address_size == 8 ? UINT64_MAX : UINT32_MAX;
  while (!c->bad && !sink->in->out_of_memory) {
    uint64_t start = fixed(c, unit->address_size), end = fixed(c, unit->address_size);
    if (c->bad || (!start && !end)) return;
    if (start == largest) base = end;
    else add_range(sink, after(base, start), after(base, end));
  }
}

static void range_list(const sink_t *sink, const dwarf_unit_t *unit, cursor_t *c) {
  const inlines_t *in = sink->in;
  uint64_t base = unit->low_pc, start, end;
  while (!c->bad && !sink->in->out_of_memory) {
    switch (u8(c)) {
      case RLE_BASE_ADDRESSX:
        if (!dwarf_indexed_address(in->dwarf, unit, uleb(c), &base)) return;
        break;
      case RLE_STARTX_ENDX: {
        uint64_t first = uleb(c), second = uleb(c);
        if (dwarf_indexed_address(in->dwarf, unit, first, &start) && dwarf_indexed_address(in->dwarf, unit, second, &end))
          add_range(sink, start, end);
        break;
      }
      case RLE_STARTX_LENGTH: {
        uint64_t index = uleb(c), length = uleb(c);
        if (dwarf_indexed_address(in->dwarf, unit, index, &start)) add_range(sink, start, after(start, length));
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
static void add_ranges(const sink_t *sink, const dwarf_unit_t *unit, const die_t *die) {
  inlines_t *in = sink->in;
  value_t ranges = die->values[RANGES], high = die->values[HIGH_PC];
  if (!ranges.form) {
    uint64_t start, end, length;
    if (!dwarf_address(in->dwarf, unit, die->values[LOW_PC], &start)) return;
    if (dwarf_address(in->dwarf, unit, high, &end)) add_range(sink, start, end);
    else if (dwarf_constant(high, &length)) add_range(sink, start, after(start, length));
    return;
  }
  bool new_form = unit->version >= 5;
  bytes_t section = new_form ? in->dwarf->sections.range_lists : in->dwarf->sections.ranges;
  uint64_t offset, relative;
  if (ranges.form == FORM_RNGLISTX) {
    if (unit->rnglists_base == NOWHERE ||
        !dwarf_table_entry(section, unit->rnglists_base, ranges.number, unit->offset_size, &relative))
      return;
    offset = after(unit->rnglists_base, relative);
  } else if (!dwarf_constant(ranges, &offset)) {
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

// ---- the functions of the units ----

static void index_unit(inlines_t *in, size_t index) {
  const dwarf_unit_t *unit = &in->dwarf->units.list[index];
  if (!unit->compile) return;
  cursor_t c = dwarf_entries(in->dwarf, unit, unit->dies);
  die_t die;
  if (!dwarf_read(in->dwarf, unit, &c, &die)) return;
  // Version 2 has no lists of ranges, so one range there need not hold all the code of a unit.
  in->functions[index].complete = die.values[RANGES].form || (die.values[HIGH_PC].form && unit->version > 2);
  add_ranges(&(sink_t){in, &in->unit_ranges, 0, index}, unit, &die);
}

static void index_units(inlines_t *in) {
  in->indexed = true;
  for (size_t i = 0; i < in->dwarf->units.count; i++) index_unit(in, i);
  flatten(in, &in->unit_ranges, &in->unit_pieces);
}

typedef struct {
  size_t *list;
  size_t count, cap;
} ancestors_t;

// Adds the node for a function or an inlined function, and its ranges. Returns the node that
// holds the entry's children.
static size_t add_function(inlines_t *in, size_t unit_index, const die_t *die, uint64_t offset, size_t enclosing,
                           size_t depth, ranges_t *ranges) {
  functions_t *functions = &in->functions[unit_index];
  bool inlined = die->tag == TAG_INLINED_SUBROUTINE;
  node_t node = {.die = offset, .parent = inlined ? enclosing : NO_NODE, .inlined = inlined};
  if (!dwarf_constant(die->values[CALL_FILE], &node.call_file)) node.call_file = UINT64_MAX;
  if (!dwarf_constant(die->values[CALL_LINE], &node.call_line)) node.call_line = 0;
  size_t index = functions->nodes.count, before = ranges->count;
  add_ranges(&(sink_t){in, ranges, depth, index}, &in->dwarf->units.list[unit_index], die);
  // A function without code is a declaration or the model of its inlined copies.
  if (!inlined && ranges->count == before) return NO_NODE;
  if (!PUSH(in, functions->nodes, node)) {
    ranges->count = before;
    return NO_NODE;
  }
  return index;
}

// Reads all entries of a unit. The tree is walked with a list of its own, however deep it is.
static void load_unit(inlines_t *in, size_t index, ranges_t *ranges) {
  const dwarf_unit_t *unit = &in->dwarf->units.list[index];
  in->functions[index].loaded = true;
  cursor_t c = dwarf_entries(in->dwarf, unit, unit->dies);
  ancestors_t outer = {0};
  size_t enclosing = NO_NODE;
  die_t die;
  while (left(&c) && !in->out_of_memory) {
    uint64_t offset = (uint64_t)(c.at - in->dwarf->sections.info.data);
    if (!dwarf_read(in->dwarf, unit, &c, &die)) break;
    if (!die.tag) {
      if (outer.count) enclosing = outer.list[--outer.count];
      continue;
    }
    size_t inside = enclosing;
    if (die.tag == TAG_SUBPROGRAM || die.tag == TAG_INLINED_SUBROUTINE)
      inside = add_function(in, index, &die, offset, enclosing, outer.count, ranges);
    if (die.children) {
      if (!PUSH(in, outer, enclosing)) break;
      enclosing = inside;
    }
  }
  free(outer.list);
  flatten(in, ranges, &in->functions[index].pieces);
}

// Reads the units whose entry does not give all their addresses, so that their functions say which they are.
static void search_incomplete(inlines_t *in) {
  in->searched_incomplete = true;
  ranges_t ranges = {0};
  for (size_t i = 0; i < in->dwarf->units.count && !in->out_of_memory; i++) {
    const functions_t *functions = &in->functions[i];
    if (!in->dwarf->units.list[i].compile || functions->complete) continue;
    ranges.count = 0;
    if (!functions->loaded) load_unit(in, i, &ranges);
    for (size_t j = 0; j < functions->pieces.count; j++)
      PUSH(in, in->unit_ranges, (range_t){functions->pieces.list[j].start, functions->pieces.list[j].end, 0, i});
  }
  free(ranges.list);
  flatten(in, &in->unit_ranges, &in->unit_pieces);
}

// ---- names ----

// A linkage name anywhere along the references goes before a plain name.
static void find_name(inlines_t *in, node_t *node) {
  node->named = true;
  const char *plain = NULL;
  uint64_t at = node->die;
  for (int step = 0; step < DEEPEST_ORIGIN; step++) {
    const dwarf_unit_t *unit = dwarf_unit_at(in->dwarf, at);
    if (!unit) break;
    cursor_t c = dwarf_entries(in->dwarf, unit, at);
    if (left(&c) > in->name_budget) c.end = c.at + in->name_budget;
    const uint8_t *start = c.at;
    die_t die;
    bool read = dwarf_read(in->dwarf, unit, &c, &die);
    in->name_budget -= (uint64_t)(c.bad ? c.end - start : c.at - start);
    if (!read || !die.tag) break;
    const char *linkage = dwarf_string(in->dwarf, unit, die.values[LINKAGE_NAME]);
    if (linkage && *linkage) {
      node->name = (name_t){.raw = linkage};
      return;
    }
    if (!plain) plain = dwarf_string(in->dwarf, unit, die.values[NAME]);
    at = dwarf_reference(unit, die.values[die.values[ORIGIN].form ? ORIGIN : SPECIFICATION]);
  }
  // GCC gives this name and no other one to the function of a lambda.
  if (plain && !strcmp(plain, "operator()")) plain = "{lambda}";
  node->name = (name_t){.raw = plain, .pretty = (char *)plain};
}

// ---- the interface ----

inlines_t *inlines_open(dwarf_t *dwarf, const spans_t *code) {
  inlines_t *in = calloc(1, sizeof *in);
  if (!in) return NULL;
  in->dwarf = dwarf;
  in->code = code;
  // One more, because there may be no unit.
  in->functions = calloc(dwarf->units.count + 1, sizeof *in->functions);
  if (!in->functions) {
    free(in);
    return NULL;
  }
  const dwarf_sections_t *sections = &dwarf->sections;
  in->range_budget = 4 * ((uint64_t)sections->ranges.size + sections->range_lists.size) + (1 << 16);
  in->name_budget = 32 * (uint64_t)sections->info.size + (1 << 16);
  return in;
}

void inlines_close(inlines_t *in) {
  if (!in) return;
  for (size_t i = 0; i < in->dwarf->units.count; i++) {
    functions_t *functions = &in->functions[i];
    for (size_t j = 0; j < functions->nodes.count; j++) free_name(&functions->nodes.list[j].name);
    free(functions->nodes.list);
    free(functions->pieces.list);
  }
  free(in->functions);
  free(in->unit_ranges.list);
  free(in->unit_pieces.list);
  free(in);
}

static bool show(inlines_t *in, size_t unit_index, size_t index, inlined_t *out) {
  functions_t *functions = &in->functions[unit_index];
  if (index == NO_NODE || !functions->nodes.list[index].inlined) return false;
  node_t *node = &functions->nodes.list[index];
  if (!node->named) find_name(in, node);
  uint64_t line_program = in->dwarf->units.list[unit_index].stmt_list;
  *out = (inlined_t){&node->name, line_program, node->call_file, node->call_line, unit_index, index};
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
  const functions_t *functions = &in->functions[index];
  if (!functions->loaded) {
    ranges_t ranges = {0};
    load_unit(in, index, &ranges);
    free(ranges.list);
  }
  const piece_t *function = piece_at(&functions->pieces, address);
  return function && show(in, index, function->owner, out);
}

bool inlines_outer(inlines_t *in, inlined_t *frame) {
  return show(in, frame->unit, in->functions[frame->unit].nodes.list[frame->node].parent, frame);
}