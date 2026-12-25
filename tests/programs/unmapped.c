// A large block is given back to the system while another thread still reads it. With an argument it
// only becomes read-only while another thread writes to it.
#include <pthread.h>
#include <stdlib.h>
#include <sys/mman.h>

enum { SIZE = 1 << 20 };
static char *volatile buffer;
static int protects;

static void *work(void *unused) {
  char *b = buffer;
  if (!b) return NULL;
  if (protects) b[8] = 1;
  return b[4000] ? unused : NULL;
}

static void *finish(void *unused) {
  char *b = buffer;
  buffer = NULL;
  if (protects) mprotect(b, SIZE, PROT_READ);
  else free(b);
  return unused;
}

int main(int argc, char **argv) {
  pthread_t t[2];
  (void)argv;
  protects = argc > 1;
  buffer = protects ? mmap(NULL, SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) : calloc(1, SIZE);
  pthread_create(&t[0], NULL, work, NULL);
  pthread_create(&t[1], NULL, finish, NULL);
  for (int i = 0; i < 2; i++) pthread_join(t[i], NULL);
}
