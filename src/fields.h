// What the programmer calls some bytes of a variable, such as `.items[2].id`, from the DWARF entries of the
// variables and their types.
#ifndef HEISENBOX_FIELDS_H
#define HEISENBOX_FIELDS_H

#include "dwarf.h"

typedef struct fields fields_t;

typedef struct {
  bool piece;      // the object is only a piece of the variable, which the number at the end of its symbol tells
  char path[128];  // the members and elements that lead to the bytes, empty if there are none
  uint64_t rest;   // offset of the bytes in what that names
} field_t;

// Collects the variables with a fixed address. The entries must live as long as the result. Null if there is no memory.
fields_t *fields_open(dwarf_t *dwarf);
void fields_close(fields_t *f);

// An object of the symbol table, and `size` bytes in it. With a size of 0 the address is a pointer, and what begins
// there is meant, however large it is. False if nothing is known for certain.
typedef struct {
  const char *symbol;
  uint64_t start, length, address, size;
} memory_t;
bool fields_find(fields_t *f, const memory_t *m, field_t *out);

#endif
