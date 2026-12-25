// Two processes write to a pipe. Nothing says who comes first.
#include <sys/wait.h>
#include <unistd.h>

int main(void) {
  int ends[2];
  char got[2];
  if (pipe(ends)) return 3;
  for (int i = 0; i < 2; i++) {
    if (fork()) continue;
    char mine = 'a' + (char)i;
    _exit(write(ends[1], &mine, 1) != 1);
  }
  for (int i = 0; i < 2; i++) wait(NULL);
  if (read(ends[0], got, 2) != 2) return 3;
  return got[0] != 'a';
}
