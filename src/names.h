// Gives names to code of the guest. For this it gets the programs that were executed out of
// the box and reads their symbols.
#ifndef HEISENBOX_NAMES_H
#define HEISENBOX_NAMES_H

#include "box.h"
#include "symbols.h"

#define MAX_FRAMES 24

typedef struct {
  char *function;          // null if unknown
  char *file;              // source file, null if unknown
  int line;
  char *object;            // the program or library, as the guest sees it
  uint64_t offset;         // in that file
  bool library;            // the source belongs to a language or its library
} frame_t;

typedef struct {
  frame_t frame[MAX_FRAMES];  // innermost first
  uint32_t count;
  uint32_t own;            // the first one that is most likely the user's own code
} trace_t;

typedef struct {
  const char *path;
  text_t bytes;
  symbols_t *symbols;      // null if it has none, or has not been needed so far
  bool read;
} file_t;

typedef struct {
  file_t *list;
  uint32_t count;
} files_t;

// Everything that names depend on in one run.
typedef struct {
  const files_t *files;
  mapping_t *mappings;
  uint32_t mapping_count;
  thread_t *threads;
  uint32_t thread_count;
  uint32_t older;          // how many of them existed when the test began
} names_t;

// Gets the programs that have been executed so far. Starts other runs for that.
void files_read(files_t *f, box_t *b);
void files_free(files_t *f);

// Remembers the run that has just ended.
names_t names_of(const machine_t *m, const files_t *files);
void names_free(names_t *n);

char *copy_text(const char *text);
frame_t name_code(const names_t *n, uint32_t thread, uint64_t pc);

// Whether this is code of the user, as far as debug information tells.
bool own_code(const names_t *n, uint32_t thread, uint64_t pc);
trace_t name_stack(const names_t *n, uint32_t thread, uint64_t pc, const uint64_t *back, uint32_t depth);
void free_frame(frame_t *f);
void free_trace(trace_t *t);

// The variable of a program that contains this address. False if there is none.
bool name_variable(const names_t *n, uint32_t thread, uint64_t va, char *out, size_t size);

// Where the variable with this name is in the memory of the thread. False if there is none.
bool name_object(const names_t *n, uint32_t thread, const char *name, uint64_t *va);

#endif
