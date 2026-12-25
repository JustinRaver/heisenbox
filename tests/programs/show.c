// Shows what the box gives to a program: arguments, variables, folder, user, files.
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
  char text[200];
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
