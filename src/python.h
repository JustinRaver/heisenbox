// Reads which line of Python a thread of the box is executing, from the memory of a CPython
// of version 3.13 or later. Such a CPython says itself where its fields are.
#ifndef HEISENBOX_PYTHON_H
#define HEISENBOX_PYTHON_H

#include "names.h"

typedef struct {
  char *function;          // qualified name, null if nothing is known
  char *file;
  int line;
} script_t;

// Whether one of these files is such a CPython.
bool python_present(const files_t *files);

// The innermost Python frame of a thread at a moment. The page table `satp` maps its memory.
script_t python_frame(cpu_t *c, const names_t *n, uint32_t thread, uint32_t age, uint64_t satp);
void free_script(script_t *s);

#endif
