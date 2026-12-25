// Stands in for /bin/sh in the tests of --setup: writes down the command that it was given, and
// leaves two processes behind like one that starts a server. One ends at once, one stays.
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
  if (argc < 3 || strcmp(argv[1], "-ec")) return 1;
  FILE *f = fopen("/made", "w");
  if (!f) return 1;
  fprintf(f, "%s\n", argv[2]);
  if (fclose(f)) return 1;
  if (!fork()) return 3;
  if (!fork()) pause();
  return 0;
}
