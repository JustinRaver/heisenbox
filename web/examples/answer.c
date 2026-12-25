#include <pthread.h>
#include <stdio.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static int client, server;

static void *serve(void *unused) {
  int question;
  while (read(server, &question, sizeof question) == sizeof question) {
    int answer = question * question;
    write(server, &answer, sizeof answer);
  }
  return unused;
}

static int ask(int question) {
  int answer;
  write(client, &question, sizeof question);
  return read(client, &answer, sizeof answer) == sizeof answer ? answer : -1;
}

int main(void) {
  int ends[2];
  struct timeval patience = {.tv_usec = 200000};
  pthread_t thread;
  socketpair(AF_UNIX, SOCK_STREAM, 0, ends);
  client = ends[0], server = ends[1];
  setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof patience);
  pthread_create(&thread, NULL, serve, NULL);
  int first = ask(2), second = ask(3);
  printf("2 * 2 = %d, 3 * 3 = %d\n", first, second);
  return second != -1 && second != 9;
}
