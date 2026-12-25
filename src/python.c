// The memory of the guest may hold anything here: every loop and every length has a limit,
// and whatever does not add up is unknown.
#include "python.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define RUNTIME "_PyRuntime"

enum {
  MOST_INTERPRETERS = 16, MOST_THREAD_STATES = 4096, MOST_ENTRY_FRAMES = 16,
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

static uint64_t current_frame(const reader_t *r, uint64_t runtime, int32_t tid) {
  uint64_t interpreter, state, native, frame;
  if (!peek_field(r, runtime, INTERPRETERS_HEAD, &interpreter)) return 0;
  for (int i = 0; interpreter && i < MOST_INTERPRETERS; i++) {
    if (!peek_field(r, interpreter, THREADS_HEAD, &state)) return 0;
    for (int k = 0; state && k < MOST_THREAD_STATES; k++) {
      if (!peek_field(r, state, NATIVE_THREAD_ID, &native)) break;
      // A thread has a state in every interpreter that it has used, but runs in only one.
      if (native == (uint64_t)tid && peek_field(r, state, CURRENT_FRAME, &frame) && frame) return frame;
      if (!peek_field(r, state, THREAD_NEXT, &state)) break;
    }
    if (!peek_field(r, interpreter, INTERPRETER_NEXT, &interpreter)) return 0;
  }
  return 0;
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

// The line of the instruction with this number, 0 if it is not known.
static int line_of(const uint8_t *table, size_t size, int32_t first, uint64_t instruction) {
  int64_t line = first, delta;
  uint64_t end = 0;
  for (size_t at = 0; at < size;) {
    uint8_t head = table[at++];
    if (!(head & 128)) return 0;
    int code = head >> 3 & 15;
    end += (head & 7) + 1;
    if (code == NO_COLUMNS || code == LONG_LOCATION) {
      if (!signed_varint(table, size, &at, &delta)) return 0;
      line += delta;
    } else if (code >= ONE_LINE && code < NO_COLUMNS) {
      line += code - ONE_LINE;
    }
    if (instruction < end) return code != NO_LOCATION && line > 0 && line <= INT_MAX ? (int)line : 0;
    while (at < size && !(table[at] & 128)) at++;  // the rest of the entry is about columns
  }
  return 0;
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

static int read_line(const reader_t *r, uint64_t frame, uint64_t code) {
  uint64_t instruction, table, size;
  int32_t first;
  uint64_t start = code + r->offset[CODE_INSTRUCTIONS];
  if (!peek_field(r, frame, FRAME_INSTRUCTION, &instruction) || instruction < start || (instruction - start) % 2) return 0;
  if (!peek(r, code + r->offset[CODE_FIRSTLINE], &first, sizeof first) || !peek_field(r, code, CODE_LINETABLE, &table)) return 0;
  if (!peek_field(r, table, BYTES_SIZE, &size) || !size || size > LONGEST_LINE_TABLE) return 0;
  uint8_t *bytes = malloc(size);
  if (!bytes) abort();
  int line = peek(r, table + r->offset[BYTES_DATA], bytes, size) ? line_of(bytes, size, first, (instruction - start) / 2) : 0;
  free(bytes);
  return line;
}

static script_t read_frame(const reader_t *r, uint64_t frame) {
  enum { TAG_BITS = 7 };  // of the references on the stack of the interpreter
  script_t s = {0};
  uint64_t code, file, function;
  if (!peek_field(r, frame, FRAME_EXECUTABLE, &code) || !(code &= ~(uint64_t)TAG_BITS)) return s;
  if (!peek_field(r, code, CODE_FILENAME, &file) || !peek_field(r, code, CODE_QUALNAME, &function)) return s;
  s.line = read_line(r, frame, code);
  if (s.line) s.file = read_str(r, file);
  if (s.file) s.function = read_str(r, function);
  if (!s.function) free_script(&s);
  return s;
}

void free_script(script_t *s) {
  free(s->function), free(s->file);
  *s = (script_t){0};
}

bool python_present(const files_t *files) {
  uint64_t address;
  for (uint32_t i = 0; i < files->count; i++)
    if (files->list[i].symbols && symbols_find_object(files->list[i].symbols, RUNTIME, &address)) return true;
  return false;
}

script_t python_frame(cpu_t *c, const names_t *n, uint32_t thread, uint32_t age, uint64_t satp) {
  reader_t r = {.cpu = c, .satp = satp};
  uint64_t runtime;
  if (!satp || !name_object(n, thread, age, RUNTIME, &runtime) || !read_offsets(&r, runtime)) return (script_t){0};
  uint64_t frame = python_code_frame(&r, current_frame(&r, runtime, n->threads[thread].pid));
  return frame ? read_frame(&r, frame) : (script_t){0};
}
