// Turns addresses of an ELF program into function names, data object names, source files and
// lines, from its symbol table and its DWARF (versions 2 to 5). The file is
// untrusted: whatever cannot be read from it is unknown. Names of C++ and Rust are
// demangled as far as they are fully understood. One symbols_t is for one thread at a time,
// because lookups keep the names they make.
#ifndef HEISENBOX_SYMBOLS_H
#define HEISENBOX_SYMBOLS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct symbols symbols_t;

typedef struct {
  const char *function;      // null if unknown
  uint64_t function_offset;  // of the address in that function
  const char *file;          // path of the source file as the compiler recorded it, null if unknown
  int line;                  // 0 if unknown
} place_t;

// Reads an ELF file that stays in memory at `data` until symbols_close. Null if it is not a 64-bit little-endian
// ELF file. All names and paths returned later live until symbols_close.
symbols_t *symbols_open(const void *data, size_t size);
void symbols_close(symbols_t *s);

// The address the linker gave to the byte at this offset of the file (through the PT_LOAD segments). False if no
// segment holds it.
bool symbols_address(const symbols_t *s, uint64_t file_offset, uint64_t *address);

// The same for the start of a mapping that holds code. It is the start of a page, and linkers let segments share
// one, so what is there in the file may belong to the segment before. False if no code is mapped from there.
bool symbols_code_address(const symbols_t *s, uint64_t file_offset, uint64_t *address);

// Function, source file and line of an instruction. False if nothing at all is known.
bool symbols_place(const symbols_t *s, uint64_t address, place_t *out);

// The functions at an address: the innermost inlined one first, the function that holds the
// address last. The first place has the line of the address, every other one the line of the
// call. Returns how many there are, at most `most`, and 0 if nothing is known.
uint32_t symbols_frames(symbols_t *s, uint64_t address, place_t *out, uint32_t most);

// The data object that contains the address. False if none does.
bool symbols_object(const symbols_t *s, uint64_t address, const char **name, uint64_t *offset, uint64_t *size);

// Writes what the programmer calls the `size` bytes at an address: a data object, and the member or element of it that
// has them all, such as `queue.items[2].id`, followed by an offset if there is more to tell. With a size of 0 the
// address is a pointer, and the name is that of the largest thing that begins there. False if no data object
// contains the address.
bool symbols_describe(symbols_t *s, uint64_t address, uint64_t size, char *out, size_t room);

// The address of the data object, or function, with this name. False if there is none.
bool symbols_find_object(const symbols_t *s, const char *name, uint64_t *address);
bool symbols_find_function(const symbols_t *s, const char *name, uint64_t *address);

#endif
