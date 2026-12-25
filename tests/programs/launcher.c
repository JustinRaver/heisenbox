// Fills much memory and then becomes another program, or starts it: launcher [fork] PROGRAM
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static char table[1 << 20];

int main(int argc, char **argv) {
  int status = 0;
  char *block = malloc(sizeof table);
  memset(table, 1, sizeof table);
  memset(block, 1, sizeof table);
  __asm__ volatile("" : : "r"(block), "r"(table) : "memory");
  if (argc < 2) return 3;
  if (strcmp(argv[1], "fork")) {
    execv(argv[1], argv + 1);
    return 3;
  }
  if (!fork()) execv(argv[2], argv + 2), _exit(3);
  wait(&status);
  return status != 0;
}
