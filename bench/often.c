// Runs a program many times, one after the other, as everybody does who looks for a rare failure,
// and counts how often it fails. A run that is not over after two seconds hangs.
//
//   cc -O2 -o often bench/often.c && ./often 100000 ./program
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
static volatile pid_t child;

static void too_late(int signal) {
  (void)signal;
  kill(child, SIGKILL);
}

int main(int argc, char **argv) {
  if (argc < 3) return 2;
  long runs = atol(argv[1]), failed = 0, hung = 0;
  struct sigaction action = {.sa_handler = too_late, .sa_flags = SA_RESTART};
  posix_spawn_file_actions_t silent;
  posix_spawn_file_actions_init(&silent);
  posix_spawn_file_actions_addopen(&silent, 1, "/dev/null", 1 /* O_WRONLY */, 0);
  sigaction(SIGALRM, &action, NULL);
  for (long i = 0; i < runs; i++) {
    int status;
    pid_t pid;
    if (posix_spawn(&pid, argv[2], &silent, NULL, argv + 2, environ)) return 2;
    child = pid;
    alarm(2);
    waitpid(pid, &status, 0);
    alarm(0);
    if (WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL) hung++;
    else failed += status != 0;
  }
  printf("%ld of %ld runs failed, %ld of them hung\n", failed + hung, runs, hung);
}
