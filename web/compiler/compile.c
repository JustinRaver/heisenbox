// Runs in the box of the web page: compiles /box/main.c and writes the program to the standard
// output. The compiler itself is TinyCC.
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

#include "libtcc.h"

static void complain(void *context, const char *message) {
  (void)context;
  fprintf(stderr, "%s\n", message);
}

int main(void) {
  static char data[1 << 16];
  TCCState *s = tcc_new();
  tcc_set_error_func(s, NULL, complain);
  tcc_set_options(s, "-gdwarf-4 -static -Wall");
  tcc_set_output_type(s, TCC_OUTPUT_EXE);
  if (chdir("/box") || tcc_add_file(s, "main.c") || tcc_output_file(s, "/tmp/main")) return 1;
  ssize_t size;
  int program = open("/tmp/main", O_RDONLY);
  while ((size = read(program, data, sizeof data)) > 0)
    for (ssize_t at = 0, done; at < size; at += done)
      if ((done = write(1, data + at, (size_t)(size - at))) <= 0) return 1;
  return size < 0;
}
