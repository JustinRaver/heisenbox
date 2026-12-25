// Shows what the box gives to a program: arguments, variables, folder, user, files.
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>
#include <unistd.h>

// Returns 0 if everything can be written at once.
static int be_loud(void) {
  static char text[100000];
  memset(text, 'x', sizeof text);
  text[sizeof text - 1] = '\n';
  struct iovec parts[2] = {{text, 5000}, {text + 95000, 5000}};
  return write(1, text, sizeof text) != sizeof text || writev(1, parts, 2) != 10000;
}

// Bytes that are no text: a zero, half a character, and one that never occurs in UTF-8.
static int write_bytes(void) {
  static const char bytes[] = "zero \0 half \xe2\x82 none \xff euro \xe2\x82\xac\n";
  return write(1, bytes, sizeof bytes - 1) > 0;
}

int main(int argc, char **argv) {
  char text[200];
  if (argc > 1 && !strcmp(argv[1], "loud")) return be_loud();
  if (argc > 1 && !strcmp(argv[1], "bytes")) return write_bytes();
  if (argc > 2 && !strcmp(argv[1], "exit")) return atoi(argv[2]);
  if (argc > 2 && !strcmp(argv[1], "raise")) raise(atoi(argv[2]));
  if (argc > 1 && !strcmp(argv[1], "wait")) pause();
  for (int i = 1; i < argc; i++) {
    FILE *f = fopen(argv[i], "r");
    if (f && fgets(text, sizeof text, f)) printf("%s: %s", argv[i], text);
    else printf("%s\n", argv[i]);
    if (f) fclose(f);
  }
  printf("GREETING=%s dir=%s uid=%d\n", getenv("GREETING"), getcwd(text, sizeof text), (int)getuid());
}
