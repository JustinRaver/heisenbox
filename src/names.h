// Gives names to code of the guest. For this it gets the programs that were executed out of
// the box and reads their symbols.
//
// A process may run one program after another, and a new process runs the program of the one that
// made it. So an address has a name only together with a moment. The `age` of a moment is the number of
// mappings that the machine had by then.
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
  enum source { OWN_SOURCE, HEADER_SOURCE, LIBRARY_SOURCE } source;
} frame_t;

typedef struct {
  frame_t frame[MAX_FRAMES];  // innermost first
  uint32_t count;
  uint32_t own;            // the first one that is most likely the user's own code
  const char *system;      // the system call in which the kernel did it, null if the thread did it itself
} trace_t;

typedef struct {
  const char *path;
  text_t bytes;
  symbols_t *symbols;      // null if it has none, or has not been needed so far
  char *go_library;        // the folder of Go's own packages when it was compiled, null if it is no Go program
  bool read;
} file_t;

typedef struct {
  file_t *list;
  uint32_t count;
  map_t sources;           // whose code the instruction at a place of a file is, plus one
} files_t;

// Everything that names depend on in one run.
typedef struct {
  files_t *files;
  mapping_t *mappings;
  uint32_t mapping_count;
  thread_t *threads;
  uint32_t thread_count;
  uint32_t older;          // how many of them existed when the test began
} names_t;

// Gets the programs that have been executed so far. Starts other runs for that.
void files_read(files_t *f, box_t *b);
void files_free(files_t *f);

// Any file of the box, as it was before the test began; nothing if it is not there. Starts another run.
text_t fetch_file(box_t *b, const char *path);

// Remembers the run that has just ended.
names_t names_of(const machine_t *m, files_t *files);
void names_free(names_t *n);

char *copy_text(const char *text);
frame_t name_code(const names_t *n, uint32_t thread, uint32_t age, uint64_t pc);

// Whose code this is, as far as debug information tells: the user's, if they wrote any of the
// functions that the compiler has put into each other here; that of a library which was compiled into
// the user's, such as a C++ template; or that of any other library.
enum source source_of(const names_t *n, uint32_t thread, uint32_t age, uint64_t pc);
trace_t name_stack(const names_t *n, uint32_t thread, uint32_t age, uint64_t pc, const uint64_t *back, uint32_t depth);
void free_frame(frame_t *f);
void free_trace(trace_t *t);

// The variable of a program, and the part of it, that has these bytes; for a pointer, `bytes` is 0. False if no
// variable contains the address.
bool name_variable(const names_t *n, uint32_t thread, uint32_t age, uint64_t va, uint64_t bytes, char *out, size_t size);

// Where the variable with this name is in the memory of the thread. False if there is none.
bool name_object(const names_t *n, uint32_t thread, uint32_t age, const char *name, uint64_t *va);

// Goes through the mappings that a thread could see at a moment, the newest first. The older ones
// may be gone since. Returns null after the last one.
typedef struct {
  const names_t *names;
  uint32_t thread, age;    // `age` is one more than the index of the last mapping that was returned
} mappings_t;
const mapping_t *next_mapping(mappings_t *w);

#endif
