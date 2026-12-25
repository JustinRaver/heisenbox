// Pretends to be CPython 3.13 or 3.14: has its _PyRuntime with the table of offsets, and keeps
// thread states, frames and code objects. In them two threads of a "pool.py" race like counter.c.
// snake VERSION [DAMAGE]: with 3.13 the lost update ends it with 1, with 3.14 it hangs. "long" is no damage: the
// main thread goes over 200 lines first, and who sees that the balance has changed goes on with another line.
#define _GNU_SOURCE
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

// ---- _Py_DebugOffsets, as in pycore_runtime.h of 3.13 and pycore_debug_offsets.h of 3.14 ----

typedef uint64_t u;

struct offsets_13 {
  char cookie[8];
  u version, free_threaded;
  struct { u size, finalizing, interpreters_head; } runtime_state;
  struct { u size, id, next, threads_head, gc, imports_modules, sysdict, builtins, ceval_gil, gil_runtime_state, enabled, locked, holder; } interpreter_state;
  struct { u size, prev, next, interp, current_frame, thread_id, native_thread_id, datastack_chunk, status; } thread_state;
  struct { u size, previous, executable, instr_ptr, localsplus, owner; } interpreter_frame;
  struct { u size, filename, name, qualname, linetable, firstlineno, argcount, localsplusnames, localspluskinds, co_code_adaptive; } code_object;
  struct { u size, ob_type; } pyobject;
  struct { u size, tp_name, tp_repr, tp_flags; } type_object;
  struct { u size, ob_item, ob_size; } tuple_object, list_object;
  struct { u size, ma_keys, ma_values; } dict_object;
  struct { u size, ob_fval; } float_object;
  struct { u size, lv_tag, ob_digit; } long_object;
  struct { u size, ob_size, ob_sval; } bytes_object;
  struct { u size, state, length, asciiobject_size; } unicode_object;
  struct { u size, collecting; } gc;
};

struct offsets_14 {
  char cookie[8];
  u version, free_threaded;
  struct { u size, finalizing, interpreters_head; } runtime_state;
  struct { u size, id, next, threads_head, threads_main, gc, imports_modules, sysdict, builtins, ceval_gil, gil_runtime_state, enabled, locked, holder,
             code_object_generation, tlbc_generation; } interpreter_state;
  struct { u size, prev, next, interp, current_frame, thread_id, native_thread_id, datastack_chunk, status; } thread_state;
  struct { u size, previous, executable, instr_ptr, localsplus, owner, stackpointer, tlbc_index; } interpreter_frame;
  struct { u size, filename, name, qualname, linetable, firstlineno, argcount, localsplusnames, localspluskinds, co_code_adaptive, co_tlbc; } code_object;
  struct { u size, ob_type; } pyobject;
  struct { u size, tp_name, tp_repr, tp_flags; } type_object;
  struct { u size, ob_item, ob_size; } tuple_object, list_object;
  struct { u size, used, table, mask; } set_object;
  struct { u size, ma_keys, ma_values; } dict_object;
  struct { u size, ob_fval; } float_object;
  struct { u size, lv_tag, ob_digit; } long_object;
  struct { u size, ob_size, ob_sval; } bytes_object;
  struct { u size, state, length, asciiobject_size; } unicode_object;
};

union {
  struct offsets_13 v13;
  struct offsets_14 v14;
} _PyRuntime;

// ---- the objects ----

typedef struct {
  u head[2];
  uint32_t state, padding;
  u length;
  char data[64];
} str_t;

enum { COMPACT = 1 << 5, ASCII = 1 << 6, ONE_BYTE = 1 << 2, TWO_BYTES = 2 << 2 };

typedef struct {
  u head[3];
  u size;
  uint8_t data[64];
} bytes_t;

typedef struct {
  u head[2];
  str_t *filename, *qualname;
  bytes_t *linetable;
  int firstlineno;
  uint16_t instructions[16];
} code_t;

typedef struct frame {
  u head;
  struct frame *previous;
  uintptr_t executable;  // a tagged reference in 3.14
  uint16_t *instr_ptr;
  char owner;
} frame_t;

typedef struct state {
  u head;
  struct state *next;
  frame_t *current_frame;
  u native_thread_id;
} state_t;

typedef struct interpreter {
  u head;
  struct interpreter *next;
  state_t *threads_head;
} interpreter_t;

static struct {
  u head;
  interpreter_t *interpreters;
} runtime_state;

static interpreter_t interpreter;
static state_t states[3];
static str_t file_name, take_name, module_name;
static bytes_t line_table;
static code_t take_code, module_code;

static void ascii(str_t *s, const char *text) {
  s->state = COMPACT | ASCII | ONE_BYTE;
  s->length = strlen(text);
  memcpy(s->data, text, s->length);
}

// Characters outside ASCII are kept 16 bytes further on.
static void wide(str_t *s, uint32_t width, const void *characters, u length) {
  s->state = COMPACT | width;
  s->length = length;
  memcpy(s->data + 16, characters, length * (width == TWO_BYTES ? 2 : 1));
}

// Instruction 0 is line 26, 1 is 27, 2 is 40, 3 has no line, the others are line 38.
static void make_line_table(void) {
  static const uint8_t table[] = {
      0x80 | 13 << 3, 12,                // no columns, 6 lines on from the first line
      0x80 | 11 << 3, 4, 9,              // one line further
      0x80 | 14 << 3, 26, 0, 1, 2,       // long form, 13 lines on
      0x80 | 15 << 3,                    // no location
      0x80 | 13 << 3, 5,                 // 2 lines back
      0x80 | 0 << 3 | 6, 0x12};          // short form, 7 more instructions
  line_table.size = sizeof table;
  memcpy(line_table.data, table, sizeof table);
}

#define FILL(table)                                                                           \
  do {                                                                                        \
    table.runtime_state.interpreters_head = offsetof(__typeof__(runtime_state), interpreters);\
    table.interpreter_state.next = offsetof(interpreter_t, next);                             \
    table.interpreter_state.threads_head = offsetof(interpreter_t, threads_head);             \
    table.thread_state.next = offsetof(state_t, next);                                        \
    table.thread_state.current_frame = offsetof(state_t, current_frame);                      \
    table.thread_state.native_thread_id = offsetof(state_t, native_thread_id);                \
    table.interpreter_frame.previous = offsetof(frame_t, previous);                           \
    table.interpreter_frame.executable = offsetof(frame_t, executable);                       \
    table.interpreter_frame.instr_ptr = offsetof(frame_t, instr_ptr);                         \
    table.interpreter_frame.owner = offsetof(frame_t, owner);                                 \
    table.code_object.filename = offsetof(code_t, filename);                                  \
    table.code_object.qualname = offsetof(code_t, qualname);                                  \
    table.code_object.linetable = offsetof(code_t, linetable);                                \
    table.code_object.firstlineno = offsetof(code_t, firstlineno);                            \
    table.code_object.co_code_adaptive = offsetof(code_t, instructions);                      \
    table.bytes_object.ob_size = offsetof(bytes_t, size);                                     \
    table.bytes_object.ob_sval = offsetof(bytes_t, data);                                     \
    table.unicode_object.state = offsetof(str_t, state);                                      \
    table.unicode_object.length = offsetof(str_t, length);                                    \
    table.unicode_object.asciiobject_size = offsetof(str_t, data);                            \
  } while (0)

// runtime_state stands in for the rest of _PyRuntime: the table says how far it is from the start.
static void make_runtime(int minor) {
  u to_runtime_state = (u)((char *)&runtime_state - (char *)&_PyRuntime);
  memcpy(_PyRuntime.v14.cookie, "xdebugpy", 8);
  _PyRuntime.v14.version = 3u << 24 | (u)minor << 16 | 2 << 8 | 0xf0;
  if (minor == 13) {
    FILL(_PyRuntime.v13);
    _PyRuntime.v13.runtime_state.interpreters_head += to_runtime_state;
  } else {
    FILL(_PyRuntime.v14);
    _PyRuntime.v14.runtime_state.interpreters_head += to_runtime_state;
  }

  runtime_state.interpreters = &interpreter;
  interpreter.threads_head = &states[0];
  states[0].next = &states[1];
  states[1].next = &states[2];

  make_line_table();
  ascii(&file_name, "/app/pool.py");
  ascii(&take_name, "Pool.take");
  if (minor == 13) wide(&module_name, ONE_BYTE, "v\xe9rifier", 8);
  else wide(&module_name, TWO_BYTES, (uint16_t[]){'v', 0xe9, 'r', 0x3bb}, 4);
  take_code = (code_t){.filename = &file_name, .qualname = &take_name, .linetable = &line_table, .firstlineno = 20};
  module_code = (code_t){.filename = &file_name, .qualname = &module_name, .linetable = &line_table, .firstlineno = 20};
}

typedef struct {
  state_t *state;
  frame_t entry, frame;  // the interpreter's own frame on top of the one of the Python function
  int amount;
} python_thread_t;

static python_thread_t python_threads[3];

static void enter(python_thread_t *t, state_t *state, code_t *code) {
  t->state = state;
  t->frame = (frame_t){.executable = (uintptr_t)code | 1, .instr_ptr = code->instructions};
  t->entry = (frame_t){.previous = &t->frame, .owner = 3};
  state->current_frame = &t->entry;
  state->native_thread_id = (u)gettid();
}

static void at(python_thread_t *t, code_t *code, int instruction) {
  __atomic_signal_fence(__ATOMIC_SEQ_CST);  // no access of the program moves to another line
  *(uint16_t *volatile *)&t->frame.instr_ptr = code->instructions + instruction;
  __atomic_signal_fence(__ATOMIC_SEQ_CST);
}

static void damage(const char *how) {
  static str_t endless;
  if (!strcmp(how, "cycle")) {
    interpreter.next = &interpreter;
    states[0].next = &states[0];
    states[0].native_thread_id = 0;
  } else if (!strcmp(how, "pointer")) {
    interpreter.threads_head = (state_t *)0x5eadbeef000;
  } else if (!strcmp(how, "frames")) {
    for (int i = 0; i < 3; i++) python_threads[i].entry.previous = &python_threads[i].entry;
  } else if (!strcmp(how, "code")) {
    for (int i = 0; i < 3; i++) python_threads[i].frame.executable = 0x5eadbeef000;
  } else if (!strcmp(how, "text")) {
    endless = file_name;
    endless.length = 1ull << 60;
    take_code.filename = module_code.filename = &endless;
  } else if (!strcmp(how, "table")) {
    line_table.size = ~0ull;
  } else if (!strcmp(how, "offsets")) {
    _PyRuntime.v14.thread_state.current_frame = 1ull << 50;
  } else if (!strcmp(how, "version")) {
    _PyRuntime.v14.version = 0x036300f0;
  } else if (!strcmp(how, "threaded")) {
    _PyRuntime.v14.free_threaded = 1;
  }
}

static int balance = 100;
static const char *how_damaged = "";
static int is_long;

static void *spend(void *argument) {
  python_thread_t *t = argument;
  enter(t, &states[t - python_threads], &take_code);
  damage(how_damaged);
  at(t, &take_code, 0);
  int before = balance;
  at(t, &take_code, 1);
  balance = before - t->amount;
  if (is_long) at(t, &take_code, before < 100 ? 2 : 4);
  return NULL;
}

int main(int argc, char **argv) {
  int minor = argc > 1 && !strcmp(argv[1], "3.13") ? 13 : 14;
  if (argc > 2) how_damaged = argv[2];
  is_long = !strcmp(how_damaged, "long");
  make_runtime(minor);
  enter(&python_threads[0], &states[0], &module_code);
  at(&python_threads[0], &module_code, 4);
  for (int i = 0; is_long && i < 200; i++) at(&python_threads[0], &module_code, i % 2);
  damage(how_damaged);

  pthread_t threads[2];
  python_threads[1].amount = 30;
  python_threads[2].amount = 50;
  for (int i = 0; i < 2; i++) pthread_create(&threads[i], NULL, spend, &python_threads[i + 1]);
  for (int i = 0; i < 2; i++) pthread_join(threads[i], NULL);

  at(&python_threads[0], &module_code, 2);
  int left = balance;
  printf("balance %d\n", left);
  if (left != 20 && minor == 14) {
    fflush(stdout);
    static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mutex);
    pthread_mutex_lock(&mutex);
  }
  return left != 20;
}
