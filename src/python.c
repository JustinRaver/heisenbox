// The memory of the guest may hold anything here: every loop and every length has a limit,
// and whatever does not add up is unknown.
#include "python.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define RUNTIME "_PyRuntime"

enum {
  MOST_INTERPRETERS = 16, MOST_THREAD_STATES = 4096, MOST_ENTRY_FRAMES = 16, MOST_FRAMES = 1000,
  LONGEST_TEXT = 4096, LONGEST_LINE_TABLE = 1 << 20, FURTHEST_FIELD = 1 << 24
};
enum { OWNED_BY_INTERPRETER = 3, LAST_OWNER = 4 };   // from 3 on: frames with which C code enters the interpreter
enum { NO_LOCATION = 15, LONG_LOCATION = 14, NO_COLUMNS = 13, ONE_LINE = 10 };

enum field {
  INTERPRETERS_HEAD, INTERPRETER_NEXT, THREADS_HEAD, THREAD_NEXT, CURRENT_FRAME, NATIVE_THREAD_ID, FRAME_PREVIOUS, FRAME_EXECUTABLE,
  FRAME_INSTRUCTION, FRAME_OWNER, CODE_FILENAME, CODE_QUALNAME, CODE_LINETABLE, CODE_FIRSTLINE, CODE_INSTRUCTIONS, BYTES_SIZE, BYTES_DATA,
  TEXT_STATE, TEXT_LENGTH, TEXT_DATA, FIELDS
};

// Which number of _Py_DebugOffsets each field is, counted behind its header. Taken from
// pycore_runtime.h (3.13) and pycore_debug_offsets.h (3.14, 3.15) of CPython.
static const struct {
  uint8_t minor, at[FIELDS];
} layouts[] = {
    {13, {2, 5, 6, 18, 20, 22, 26, 27, 28, 30, 32, 34, 35, 36, 40, 62, 63, 65, 66, 67}},
    {14, {2, 5, 6, 21, 23, 25, 29, 30, 31, 33, 37, 39, 40, 41, 45, 72, 73, 75, 76, 77}},
    {15, {2, 5, 6, 21, 23, 28, 37, 38, 39, 41, 45, 47, 48, 49, 53, 84, 85, 87, 88, 89}},
};

typedef struct {
  cpu_t *cpu;
  uint64_t satp;
  uint64_t offset[FIELDS];
} reader_t;

static bool peek(const reader_t *r, uint64_t address, void *out, size_t size) { return cpu_peek(r->cpu, r->satp, address, out, size); }

static bool peek_field(const reader_t *r, uint64_t object, enum field field, uint64_t *out) {
  return object && peek(r, object + r->offset[field], out, sizeof *out);
}

// The table at the start of _PyRuntime. Only final releases: the layout changes before them.
static bool read_offsets(reader_t *r, uint64_t runtime) {
  struct {
    char cookie[8];
    uint64_t version, free_threaded;
  } header;
  if (!peek(r, runtime, &header, sizeof header) || memcmp(header.cookie, "xdebugpy", 8)) return false;
  uint64_t major = header.version >> 24, minor = header.version >> 16 & 0xff, level = header.version >> 4 & 0xf;
  // Without the global lock, threads execute private copies of the code, which this does not follow.
  if (major != 3 || level != 0xf || header.free_threaded) return false;
  for (size_t i = 0; i < sizeof layouts / sizeof *layouts; i++) {
    if (layouts[i].minor != minor) continue;
    for (int f = 0; f < FIELDS; f++)
      if (!peek(r, runtime + sizeof header + 8 * layouts[i].at[f], &r->offset[f], 8) || r->offset[f] >= FURTHEST_FIELD) return false;
    return true;
  }
  return false;
}

// The thread state with which a thread runs Python code, 0 if there is none.
static uint64_t find_state(const reader_t *r, uint64_t runtime, int32_t tid) {
  uint64_t interpreter, state, native, frame, idle = 0;
  if (!peek_field(r, runtime, INTERPRETERS_HEAD, &interpreter)) return 0;
  for (int i = 0; interpreter && i < MOST_INTERPRETERS; i++) {
    if (!peek_field(r, interpreter, THREADS_HEAD, &state)) return 0;
    for (int k = 0; state && k < MOST_THREAD_STATES; k++) {
      if (!peek_field(r, state, NATIVE_THREAD_ID, &native)) break;
      // A thread has a state in every interpreter that it has used, but runs in only one.
      if (native == (uint64_t)tid && peek_field(r, state, CURRENT_FRAME, &frame)) {
        if (frame) return state;
        idle = state;
      }
      if (!peek_field(r, state, THREAD_NEXT, &state)) break;
    }
    if (!peek_field(r, interpreter, INTERPRETER_NEXT, &interpreter)) return idle;
  }
  return idle;
}

// The innermost frame that runs Python code, 0 if there is none.
static uint64_t python_code_frame(const reader_t *r, uint64_t frame) {
  for (int i = 0; frame && i < MOST_ENTRY_FRAMES; i++) {
    uint8_t owner;
    if (!peek(r, frame + r->offset[FRAME_OWNER], &owner, 1) || owner > LAST_OWNER) return 0;
    if (owner < OWNED_BY_INTERPRETER) return frame;
    if (!peek_field(r, frame, FRAME_PREVIOUS, &frame)) return 0;
  }
  return 0;
}

// ---- the location table of a code object, see InternalDocs/code_objects.md ----

static bool signed_varint(const uint8_t *table, size_t size, size_t *at, int64_t *out) {
  uint64_t value = 0;
  for (int shift = 0; shift < 36 && *at < size; shift += 6) {
    uint8_t byte = table[(*at)++];
    value |= (uint64_t)(byte & 63) << shift;
    if (byte & 64) continue;
    *out = value & 1 ? -(int64_t)(value >> 1) : (int64_t)(value >> 1);
    return true;
  }
  return false;
}

// Writes down the line of every instruction, 0 where there is none, and returns how many it knows.
static uint32_t decode_lines(const uint8_t *table, size_t size, int32_t first, int *lines) {
  int64_t line = first, delta;
  uint32_t count = 0;
  for (size_t at = 0; at < size;) {
    uint8_t head = table[at++];
    if (!(head & 128)) return count;
    int code = head >> 3 & 15;
    if (code == NO_COLUMNS || code == LONG_LOCATION) {
      if (!signed_varint(table, size, &at, &delta)) return count;
      line += delta;
    } else if (code >= ONE_LINE && code < NO_COLUMNS) {
      line += code - ONE_LINE;
    }
    for (int i = 0; i <= (head & 7); i++) lines[count++] = code != NO_LOCATION && line > 0 && line <= INT_MAX ? (int)line : 0;
    while (at < size && !(table[at] & 128)) at++;  // the rest of the entry is about columns
  }
  return count;
}

// ---- Python objects ----

static size_t put_utf8(uint32_t c, char *out) {
  if (c < 0x20 || c == 0x7f || (c >= 0xd800 && c < 0xe000) || c > 0x10ffff) c = '?';  // it goes to a terminal
  if (c < 0x80) {
    out[0] = (char)c;
    return 1;
  }
  size_t length = c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
  for (size_t i = length; i-- > 1; c >>= 6) out[i] = (char)(0x80 | (c & 63));
  out[0] = (char)((0xff << (8 - length)) | c);
  return length;
}

// A str that keeps its characters right behind its header, as all names and paths do.
static char *read_str(const reader_t *r, uint64_t object) {
  enum { COMPACT_HEADER_MORE = 16 };  // PyCompactUnicodeObject adds two words to PyASCIIObject
  uint32_t state;
  uint64_t length;
  if (!object || !peek(r, object + r->offset[TEXT_STATE], &state, sizeof state) || !peek_field(r, object, TEXT_LENGTH, &length)) return NULL;
  uint32_t width = state >> 2 & 7;
  bool compact = state >> 5 & 1, ascii = state >> 6 & 1;
  if (!compact || (width != 1 && width != 2 && width != 4) || (ascii && width != 1) || !length || length > LONGEST_TEXT) return NULL;
  uint64_t data = object + r->offset[TEXT_DATA] + (ascii ? 0 : COMPACT_HEADER_MORE);
  char *text = malloc(4 * length + 1);
  if (!text) abort();
  size_t at = 0;
  for (uint64_t i = 0; i < length; i++) {
    uint32_t c = 0;
    if (!peek(r, data + i * width, &c, width)) {
      free(text);
      return NULL;
    }
    at += put_utf8(c, text + at);
  }
  text[at] = 0;
  return text;
}

static uint64_t code_of(const reader_t *r, uint64_t frame) {
  enum { TAG_BITS = 7 };  // of the references on the stack of the interpreter
  uint64_t code;
  return peek_field(r, frame, FRAME_EXECUTABLE, &code) ? code & ~(uint64_t)TAG_BITS : 0;
}

// The lines of the instructions of a code object. Null if they cannot be read.
static int *read_lines(const reader_t *r, uint64_t code, uint32_t *count) {
  uint64_t table, size;
  int32_t first;
  if (!peek(r, code + r->offset[CODE_FIRSTLINE], &first, sizeof first) || !peek_field(r, code, CODE_LINETABLE, &table)) return NULL;
  if (!peek_field(r, table, BYTES_SIZE, &size) || !size || size > LONGEST_LINE_TABLE) return NULL;
  uint8_t *bytes = malloc(size);
  int *lines = malloc(8 * size * sizeof *lines);  // one byte can stand for 8 instructions
  if (!bytes || !lines) abort();
  *count = peek(r, table + r->offset[BYTES_DATA], bytes, size) ? decode_lines(bytes, size, first, lines) : 0;
  free(bytes);
  return lines;
}

static char *read_code_text(const reader_t *r, uint64_t code, enum field which) {
  uint64_t object;
  return peek_field(r, code, which, &object) ? read_str(r, object) : NULL;
}

static script_t read_frame(const reader_t *r, uint64_t frame) {
  script_t s = {0};
  uint32_t count = 0;
  uint64_t instruction, code = code_of(r, frame), start = code + r->offset[CODE_INSTRUCTIONS];
  if (!code || !peek_field(r, frame, FRAME_INSTRUCTION, &instruction) || instruction < start || (instruction - start) % 2) return s;
  int *lines = read_lines(r, code, &count);
  if (lines && (instruction - start) / 2 < count) s.line = lines[(instruction - start) / 2];
  free(lines);
  if (s.line) s.file = read_code_text(r, code, CODE_FILENAME);
  if (s.file) s.function = read_code_text(r, code, CODE_QUALNAME);
  if (!s.function) free_script(&s);
  return s;
}

void free_script(script_t *s) {
  free(s->function), free(s->file), free(s->called);
  *s = (script_t){0};
}

#define NO_FILE "<string>"

// Whether code belongs to Python itself or to a package that was installed.
static bool is_library(const char *file, const char *function) {
  if (!strcmp(file, NO_FILE)) return !strncmp(function, "__create_fn__", 13);  // of a dataclass
  return strstr(file, "/lib/python") || strstr(file, "/site-packages/") || strstr(file, "/dist-packages/") || *file == '<';
}

bool python_present(const files_t *files) {
  uint64_t address;
  for (uint32_t i = 0; i < files->count; i++)
    if (files->list[i].symbols && symbols_find_object(files->list[i].symbols, RUNTIME, &address)) return true;
  return false;
}

static uint64_t outer_frame(const reader_t *r, uint64_t frame) {
  uint64_t outer;
  return peek_field(r, frame, FRAME_PREVIOUS, &outer) ? python_code_frame(r, outer) : 0;
}

script_t python_frame(cpu_t *c, const names_t *n, uint32_t thread, uint32_t age, uint64_t satp) {
  reader_t r = {.cpu = c, .satp = satp};
  uint64_t runtime, frame;
  if (!satp || !name_object(n, thread, age, RUNTIME, &runtime) || !read_offsets(&r, runtime)) return (script_t){0};
  uint64_t state = find_state(&r, runtime, n->threads[thread].pid);
  if (!state || !peek_field(&r, state, CURRENT_FRAME, &frame) || !(frame = python_code_frame(&r, frame))) return (script_t){0};
  script_t innermost = read_frame(&r, frame), called = {0};
  if (!innermost.function || !is_library(innermost.file, innermost.function)) return innermost;
  for (int i = 0; i < MOST_FRAMES && (frame = outer_frame(&r, frame)); i++) {
    script_t outer = read_frame(&r, frame);
    if (!outer.function) continue;  // the interpreter puts some of its own between the others
    if (!is_library(outer.file, outer.function)) {
      outer.called = copy_text(called.function ? called.function : innermost.function);
      free_script(&innermost), free_script(&called);
      return outer;
    }
    free_script(&called);
    called = outer;
  }
  free_script(&called);
  return innermost;
}

// ---- all lines of a run ----

enum { MOST_OWN_FRAMES = 64 };

typedef struct {
  uint64_t frame;
  uint32_t code;
  int line;                // where it was last
} own_frame_t;

struct python_runner {
  reader_t reader;
  uint64_t state;          // its thread state, 0 while that is not known
  uint32_t looked_at;      // the number of mappings when there was no Python in its program, plus one
  uint64_t frame;          // that runs Python code now, or 0
  bool is_known;           // the frame has executed something since it was entered
  uint32_t code;           // of the frame, NOBODY if it is not the user's own
  own_frame_t own[MOST_OWN_FRAMES];  // frames of the user's own code that call each other, the innermost last
  uint32_t depth;
};

void python_trace_begin(python_trace_t *p, const files_t *files) {
  if (!python_present(files)) return;
  p->runners = calloc(MAX_THREADS, sizeof *p->runners);
  p->lines = malloc(MOST_PYTHON_LINES * sizeof *p->lines);
  if (!p->runners || !p->lines) abort();
}

void python_trace_free(python_trace_t *p) {
  for (uint32_t i = 0; i < p->code_count; i++) free(p->codes[i].file), free(p->codes[i].function), free(p->codes[i].lines);
  free(p->runners), free(p->codes), free(p->lines), free(p->code_index.entries), free(p->commands.entries);
  *p = (python_trace_t){0};
}

void python_forget(python_trace_t *p, uint32_t thread) {
  if (p->runners) p->runners[thread] = (python_runner_t){0};
}

// The line of a `def` is no place where its body stands, except if all of it is on that line.
static void leave_out_first_line(python_code_t *c, int32_t first) {
  bool has_others = false;
  for (uint32_t i = 0; i < c->instructions; i++) has_others |= c->lines[i] && c->lines[i] != first;
  for (uint32_t i = 0; has_others && i < c->instructions; i++)
    if (c->lines[i] == first) c->lines[i] = 0;
}

// Libraries also make code from texts. It is the user's own only if the whole program was given with -c.
static bool is_own(python_trace_t *p, const reader_t *r, uint64_t frame, const python_code_t *c, int32_t process) {
  if (is_library(c->file, c->function)) return false;
  if (strcmp(c->file, NO_FILE)) return true;
  uint32_t *given = map_put(&p->commands, (uint64_t)(uint32_t)process + 1);
  bool is_main = !strcmp(c->function, "<module>"), is_outermost = !outer_frame(r, frame);
  if (is_main && is_outermost) *given = 1;
  return *given && (!is_main || is_outermost);
}

static uint32_t find_code(python_trace_t *p, const reader_t *r, uint64_t frame, int32_t process) {
  uint64_t file, function, table, code = code_of(r, frame);
  int32_t first;
  if (!peek_field(r, code, CODE_FILENAME, &file) || !peek_field(r, code, CODE_QUALNAME, &function) || !peek_field(r, code, CODE_LINETABLE, &table) ||
      !peek(r, code + r->offset[CODE_FIRSTLINE], &first, sizeof first)) return NOBODY;
  // Another object may come to the same address later.
  uint64_t key = mix(mix(mix(mix(code, file), function), table), (uint64_t)(uint32_t)first << 32 | (uint32_t)process);
  uint32_t *known = map_put(&p->code_index, key);
  if (*known) return *known - 1;
  if (p->code_count == p->code_cap) {
    p->code_cap = p->code_cap ? p->code_cap * 2 : 64;
    p->codes = realloc(p->codes, p->code_cap * sizeof *p->codes);
    if (!p->codes) abort();
  }
  python_code_t c = {.start = code + r->offset[CODE_INSTRUCTIONS], .file = read_code_text(r, code, CODE_FILENAME)};
  if (c.file) c.function = read_code_text(r, code, CODE_QUALNAME);
  if (c.function && first > 0 && is_own(p, r, frame, &c, process)) c.lines = read_lines(r, code, &c.instructions);
  if (c.lines && strcmp(c.function, "<module>")) leave_out_first_line(&c, first);
  p->codes[p->code_count++] = c;
  *known = p->code_count;
  return p->code_count - 1;
}

static void enter_frame(python_runner_t *r, uint64_t frame) {
  r->frame = python_code_frame(&r->reader, frame);
  r->is_known = false;
}

// How many of the frames are left when this one goes on; 0 if it is not one of them.
static uint32_t depth_of(const python_runner_t *r, uint64_t frame) {
  uint32_t depth = r->depth;
  while (depth && r->own[depth - 1].frame != frame) depth--;
  return depth;
}

// The frame executes its first instruction since it was entered: it has begun, goes on after a return, or goes on after
// it has given a value to somebody else and waited. Not before that has the interpreter written down who called it.
static void know_frame(python_trace_t *p, python_runner_t *r, uint64_t last_instruction, int32_t process) {
  r->is_known = true;
  r->code = find_code(p, &r->reader, r->frame, process);
  if (r->code != NOBODY && !p->codes[r->code].lines) r->code = NOBODY;
  if (r->code == NOBODY) return;
  uint32_t depth = depth_of(r, r->frame);
  if (depth && last_instruction != p->codes[r->code].start) {
    r->depth = depth;
    return;
  }
  uint64_t caller = r->frame;
  depth = 0;
  for (int i = 0; i < MOST_FRAMES && !depth && (caller = outer_frame(&r->reader, caller)); i++) depth = depth_of(r, caller);
  r->depth = depth;
  if (r->depth == MOST_OWN_FRAMES) memmove(r->own, r->own + 1, --r->depth * sizeof *r->own);
  r->own[r->depth++] = (own_frame_t){.frame = r->frame, .code = r->code};
}

static void find_runner(python_runner_t *r, machine_t *m, files_t *files, uint32_t thread) {
  if (r->looked_at == m->mapping_count + 1) return;
  names_t now = {.files = files, .mappings = m->mappings, .mapping_count = m->mapping_count,
                 .threads = m->schedule.threads, .thread_count = m->schedule.thread_count};
  const thread_t *t = &m->schedule.threads[thread];
  uint64_t runtime, frame;
  r->reader.cpu = &m->cpu;
  r->reader.satp = m->cpu.satp;
  if (!name_object(&now, thread, m->mapping_count, RUNTIME, &runtime)) {
    r->looked_at = m->mapping_count + 1;
    return;
  }
  if (!read_offsets(&r->reader, runtime) || !(r->state = find_state(&r->reader, runtime, t->pid))) return;
  if (peek_field(&r->reader, r->state, CURRENT_FRAME, &frame) && frame) enter_frame(r, frame);
}

// Such as a lambda and what sorts with it.
static bool stands_in_same_line(const python_trace_t *p, const python_runner_t *r) {
  if (r->depth < 2 || r->own[r->depth - 2].line != r->own[r->depth - 1].line) return false;
  return !strcmp(p->codes[r->own[r->depth - 2].code].file, p->codes[r->own[r->depth - 1].code].file);
}

static void begin_line(python_trace_t *p, python_runner_t *r, uint32_t thread, uint64_t instruction, uint64_t order) {
  const python_code_t *c = &p->codes[r->code];
  uint64_t number = (instruction - c->start) / 2;
  int *last = &r->own[r->depth - 1].line;
  if (instruction < c->start || number >= c->instructions || !c->lines[number] || c->lines[number] == *last) return;
  *last = c->lines[number];
  if (stands_in_same_line(p, r)) return;
  p->lines[p->line_count++ % MOST_PYTHON_LINES] = (python_line_t){.order = order, .thread = thread, .code = r->code, .line = *last};
}

// A thread that begins with Python writes its own number into its state. From then on, the interpreter
// stores there which frame it executes, and in the frame at which instruction it is.
void python_stored(python_trace_t *p, machine_t *m, files_t *files, uint32_t thread, const access_t *a, uint64_t order) {
  if (!p->runners || a->size != 8) return;
  python_runner_t *r = &p->runners[thread];
  const thread_t *t = &m->schedule.threads[thread];
  if (!r->state) {
    if (a->value == (uint64_t)t->pid) find_runner(r, m, files, thread);
    return;
  }
  r->reader.satp = m->cpu.satp;
  if (a->va == r->state + r->reader.offset[CURRENT_FRAME]) {
    enter_frame(r, a->value);
  } else if (r->frame && a->va == r->frame + r->reader.offset[FRAME_INSTRUCTION]) {
    if (!r->is_known) know_frame(p, r, a->old, t->process);
    if (r->code != NOBODY) begin_line(p, r, thread, a->value, order);
  }
}
