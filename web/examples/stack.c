#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>

typedef struct node {
  struct node *next;
  atomic_int owners;
} node_t;

static node_t nodes[3];
static _Atomic(node_t *) top;

static void push(node_t *n) {
  atomic_fetch_sub(&n->owners, 1);
  n->next = atomic_load(&top);
  while (!atomic_compare_exchange_strong(&top, &n->next, n)) {}
}

static node_t *pop(void) {
  node_t *n = atomic_load(&top);
  while (n && !atomic_compare_exchange_strong(&top, &n, n->next)) {}
  if (n && atomic_fetch_add(&n->owners, 1)) abort();  // somebody else has it
  return n;
}

static void *use_one(void *unused) {
  pop();
  pop();
  return unused;
}

static void *use_two(void *unused) {
  node_t *first = pop();
  pop();
  if (first) push(first);
  return unused;
}

int main(void) {
  pthread_t one, two;
  for (int i = 0; i < 3; i++) nodes[i].owners = 1, push(&nodes[i]);
  pthread_create(&one, NULL, use_one, NULL);
  pthread_create(&two, NULL, use_two, NULL);
  pthread_join(one, NULL);
  pthread_join(two, NULL);
}
