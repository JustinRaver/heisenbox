// Stands in for /bin/sh in the test of --setup: writes down the command that it was given.
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
  if (argc < 3 || strcmp(argv[1], "-ec")) return 1;
  FILE *f = fopen("/made", "w");
  if (!f) return 1;
  fprintf(f, "%s\n", argv[2]);
  return fclose(f);
}
