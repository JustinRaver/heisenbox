// Stands in for /bin/sh in the tests of --setup: writes down the command that it was given, and
// leaves two processes behind. One ends at once, one stays, or becomes a server after a while.
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static void wait_a_moment(long milliseconds) { nanosleep(&(struct timespec){.tv_nsec = milliseconds * 1000000}, NULL); }

static void serve(int signal) {
  const struct sockaddr_un address = {.sun_family = AF_UNIX, .sun_path = "\0server"};
  int s = socket(AF_UNIX, SOCK_STREAM, 0);
  if (bind(s, (const struct sockaddr *)&address, sizeof address) || listen(s, 1)) _exit(signal);
}

static void stay(const char *command) {
  if (!strcmp(command, "server that sleeps")) {
    wait_a_moment(80);
    serve(0);
  } else if (!strcmp(command, "server with a timer")) {
    signal(SIGALRM, serve);
    setitimer(ITIMER_REAL, &(struct itimerval){.it_value.tv_usec = 80000}, NULL);
  }
  for (;;) pause();
}

int main(int argc, char **argv) {
  if (argc < 3 || strcmp(argv[1], "-ec")) return 1;
  FILE *f = fopen("/made", "w");
  if (!f) return 1;
  fprintf(f, "%s\n", argv[2]);
  if (fclose(f)) return 1;
  if (!fork()) return 3;
  if (!fork()) stay(argv[2]);
  wait_a_moment(10);
  return 0;
}
