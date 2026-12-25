// Tries to reach the server that tiny_shell.c has started, until it is there.
#include <sys/socket.h>
#include <sys/un.h>

int main(void) {
  const struct sockaddr_un address = {.sun_family = AF_UNIX, .sun_path = "\0server"};
  int s = socket(AF_UNIX, SOCK_STREAM, 0);
  while (connect(s, (const struct sockaddr *)&address, sizeof address)) {}
  return 0;
}
