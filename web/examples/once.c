#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

static int install(void) {
  if (access("/tmp/installed", F_OK) == 0) return 0;
  close(open("/tmp/installed", O_CREAT | O_WRONLY, 0600));
  return 1;
}

int main(void) {
  int times = 0;
  unlink("/tmp/installed");
  for (int i = 0; i < 2; i++)
    if (fork() == 0) exit(install());
  for (int status; wait(&status) > 0;) times += WEXITSTATUS(status);
  printf("installed %d times\n", times);
  return times != 1;
}
