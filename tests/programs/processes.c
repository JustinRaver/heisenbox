// Two processes check whether a file exists before they create it.
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

static int do_once(void) {
  if (access("/tmp/done", F_OK) == 0) return 0;
  close(open("/tmp/done", O_CREAT | O_WRONLY, 0600));
  return 1;
}

int main(void) {
  int times = 0;
  for (int i = 0; i < 2; i++)
    if (fork() == 0) exit(do_once());
  for (int status; wait(&status) > 0;) times += WEXITSTATUS(status);
  printf("done %d times\n", times);
  return times != 1;
}
