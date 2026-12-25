// The kernel writes what another thread reads. With an argument, two fields can be read half old, half new.
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>

static int record[2], ends[2], rounds = 1;

static void *receive(void *unused) {
  for (int i = 0; i < rounds; i++)
    if (read(ends[0], record, sizeof record) != sizeof record) exit(3);
  return unused;
}

static void *use(void *unused) {
  int first = record[0];
  int second = record[1];
  if (rounds == 1 ? first != 7 : first != second) exit(1);
  return unused;
}

int main(int argc, char **argv) {
  int sent[4] = {7, 7, 8, 8};
  pthread_t t[2];
  (void)argv;
  rounds = argc;
  if (pipe(ends) || write(ends[1], sent, sizeof sent) != sizeof sent) return 3;
  pthread_create(&t[0], NULL, receive, NULL);
  pthread_create(&t[1], NULL, use, NULL);
  for (int i = 0; i < 2; i++) pthread_join(t[i], NULL);
}
