// Reads which lines of Python the threads of the box execute, from the memory of a CPython of
// version 3.13 or later. Such a CPython says itself where its fields are.
#ifndef HEISENBOX_PYTHON_H
#define HEISENBOX_PYTHON_H

#include "names.h"

typedef struct {
  char *function;          // qualified name, null if nothing is known
  char *file;
  int line;
  char *called;            // the library function that the user's own code has called there, or null
} script_t;

// Whether one of these files is such a CPython.
bool python_present(const files_t *files);

// Where a thread is in its Python code at a moment: the innermost frame of the user's own code, or
// else the innermost one. The page table `satp` maps its memory.
script_t python_frame(cpu_t *c, const names_t *n, uint32_t thread, uint32_t age, uint64_t satp);
void free_script(script_t *s);

// ---- all lines of a run ----

// A function, or the main part of a script.
typedef struct {
  char *file, *function;
  int *lines;              // by instruction, 0 for those that belong to no line; null if it is not the user's own code
  uint32_t instructions;
  uint64_t start;          // address of the first one
} python_code_t;

// A thread has begun to execute a line.
typedef struct {
  uint64_t order;          // how much had been written down by then, see watch.h
  uint32_t thread, code;   // `code` is an index
  int line;
} python_line_t;

typedef struct python_runner python_runner_t;

typedef struct {
  python_runner_t *runners;  // by thread; null if no Python runs
  python_code_t *codes;
  uint32_t code_count, code_cap;
  map_t code_index;
  map_t commands;          // processes that run a program given with -c
  python_line_t *lines;    // a ring: only the last ones are kept
  uint64_t line_count;
} python_trace_t;

#define MOST_PYTHON_LINES (1u << 16)

void python_trace_begin(python_trace_t *p, const files_t *files);
void python_trace_free(python_trace_t *p);

// To be called for everything that a thread stores, and when it begins another program.
void python_stored(python_trace_t *p, machine_t *m, files_t *files, uint32_t thread, const access_t *a, uint64_t order);
void python_forget(python_trace_t *p, uint32_t thread);

static inline const python_line_t *python_line_at(const python_trace_t *p, uint64_t i) { return &p->lines[i % MOST_PYTHON_LINES]; }
static inline uint64_t python_first_line(const python_trace_t *p) { return p->line_count > MOST_PYTHON_LINES ? p->line_count - MOST_PYTHON_LINES : 0; }

#endif
