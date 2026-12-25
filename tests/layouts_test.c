// Says what a story would call some bytes of a program, for tests/layouts.py. Each line of the input has an address and
// a number of bytes; 0 means a pointer to the address.
#include <stdio.h>
#include <stdlib.h>

#include "symbols.h"

int main(int argc, char **argv) {
  FILE *f = argc == 2 ? fopen(argv[1], "rb") : NULL;
  if (!f) {
    fprintf(stderr, "usage: %s program < questions\n", argv[0]);
    return 2;
  }
  fseek(f, 0, SEEK_END);
  long size = ftell(f);
  rewind(f);
  uint8_t *data = malloc((size_t)size + 1);
  bool read = data && fread(data, 1, (size_t)size, f) == (size_t)size;
  fclose(f);
  symbols_t *s = read ? symbols_open(data, (size_t)size) : NULL;
  if (!s) return 2;
  unsigned long long address, bytes;
  char name[512];
  while (scanf("%llu %llu", &address, &bytes) == 2)
    puts(symbols_describe(s, address, bytes, name, sizeof name) ? name : "");
  symbols_close(s);
  free(data);
  return 0;
}
