#include <pthread.h>

typedef struct {
  pthread_mutex_t lock;
  long balance;
} account_t;

static account_t alice = {PTHREAD_MUTEX_INITIALIZER, 100};
static account_t bob = {PTHREAD_MUTEX_INITIALIZER, 100};

static void transfer(account_t *from, account_t *to, long amount) {
  pthread_mutex_lock(&from->lock);
  pthread_mutex_lock(&to->lock);
  from->balance -= amount;
  to->balance += amount;
  pthread_mutex_unlock(&to->lock);
  pthread_mutex_unlock(&from->lock);
}

static void *pay_rent(void *unused) {
  transfer(&alice, &bob, 50);
  return unused;
}

static void *pay_back(void *unused) {
  transfer(&bob, &alice, 20);
  return unused;
}

int main(void) {
  pthread_t rent, back;
  pthread_create(&rent, NULL, pay_rent, NULL);
  pthread_create(&back, NULL, pay_back, NULL);
  pthread_join(rent, NULL);
  pthread_join(back, NULL);
  return alice.balance + bob.balance != 200;
}
