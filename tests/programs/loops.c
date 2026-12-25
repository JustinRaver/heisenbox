// Loops that go round in circles for ever, and others that only look like it: something that is easy
// to overlook brings them to an end.
//   loops NAME
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define LONG_ENOUGH 80  // milliseconds: by then it has been looked at more than once

static atomic_int flag, other;
static volatile uint64_t result;

static uint64_t now(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000000000 + (uint64_t)t.tv_nsec;
}

static void rest(void) { nanosleep(&(struct timespec){.tv_nsec = LONG_ENOUGH * 1000000}, NULL); }

static pthread_t start(void *(*function)(void *)) {
  pthread_t t;
  if (pthread_create(&t, NULL, function, NULL)) _exit(2);
  return t;
}

static void raise_flag(int signal) { atomic_fetch_add(&flag, signal != 0); }

// Reads something that never changes. All that is different in the next round has to be seen elsewhere.
static inline void glance(void) { (void)atomic_load_explicit(&other, memory_order_relaxed); }

// ---- they end ----

static void counts_in_memory(void) {  // and has the same in all registers afterwards
  int count = 0, goes_on;
  do {
    __asm__ volatile("lw %0, %1\n addiw %0, %0, 1\n sw %0, %1\n sltu %0, %0, %2" : "=&r"(goes_on), "+m"(count) : "r"(12000000));
    glance();
  } while (goes_on);
}

static void counts_in_registers(void) {
  uint64_t x = 88172645463325252;
  for (int i = 0; i < 10000000; i++, glance()) x ^= x << 13, x ^= x >> 7, x ^= x << 17;
  result = x;
}

static void counts_in_floats(void) {
  double x = 0;
  for (; x < 2e7; x += 1) glance();
  result = (uint64_t)x;
}

static void asks_for_the_time(void) {
  for (uint64_t end = now() + LONG_ENOUGH * 1000000; now() < end;) {}
}

static void reads_the_clock(void) {  // and has the same in all registers afterwards
  uint64_t end, goes_on;
  __asm__ volatile("rdtime %0" : "=r"(end));
  end += LONG_ENOUGH * 1000000;
  do {
    __asm__ volatile("rdtime %0\n sltu %0, %0, %1" : "=&r"(goes_on) : "r"(end));
    glance();
  } while (goes_on);
}

static void waits_for_an_alarm(void) {
  signal(SIGALRM, raise_flag);
  setitimer(ITIMER_REAL, &(struct itimerval){.it_value.tv_usec = LONG_ENOUGH * 1000}, NULL);
  while (!flag) {}
}

static void waits_for_many_alarms(void) {
  struct timeval often = {.tv_usec = LONG_ENOUGH * 1000 / 4};
  signal(SIGALRM, raise_flag);
  setitimer(ITIMER_REAL, &(struct itimerval){often, often}, NULL);
  while (flag < 6) {}
}

static void *sleeps(void *unused) {
  rest();
  flag = 1;
  return unused;
}

static void waits_for_a_sleeper(void) {
  start(sleeps);
  while (!flag) sched_yield();
}

static void *waits_with_a_limit(void *unused) {
  static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
  static pthread_cond_t condition = PTHREAD_COND_INITIALIZER;
  struct timespec end;
  clock_gettime(CLOCK_REALTIME, &end);
  end.tv_nsec += LONG_ENOUGH * 1000000;
  if (end.tv_nsec >= 1000000000) end.tv_sec++, end.tv_nsec -= 1000000000;
  pthread_mutex_lock(&mutex);
  while (pthread_cond_timedwait(&condition, &mutex, &end) != ETIMEDOUT) {}
  pthread_mutex_unlock(&mutex);
  flag = 1;
  return unused;
}

static void waits_for_a_timeout(void) {
  start(waits_with_a_limit);
  while (!flag) {}
}

static void *blinks(void *unused) {
  while (!other) {
    flag = 1;
    for (volatile int i = 0; i < 2; i++) {}
    flag = 0;
    for (volatile int i = 0; i < 20; i++) {}
  }
  return unused;
}

static void waits_for_glimpses(void) {
  start(blinks);
  for (int i = 0; i < 3; i++) {
    while (!flag) {}
    while (flag) {}
  }
  other = 1;
}

// The kernel holds the second byte back until the first one is acknowledged, and the other side
// takes 40 ms for that. No program has set a timer for it.
static void waits_for_the_network(void) {
  struct sockaddr_in address = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
  socklen_t size = sizeof address;
  int listener = socket(AF_INET, SOCK_STREAM, 0), here = socket(AF_INET, SOCK_STREAM, 0);
  if (bind(listener, (void *)&address, size) || listen(listener, 1) || getsockname(listener, (void *)&address, &size)) _exit(2);
  if (connect(here, (void *)&address, size)) _exit(2);
  int there = accept4(listener, NULL, NULL, SOCK_NONBLOCK);
  char byte = 1;
  for (int i = 0; i < 6; i++) {
    if (write(here, &byte, 1) != 1 || write(here, &byte, 1) != 1) _exit(2);
    for (int got = 0; got < 2;) got += read(there, &byte, 1) == 1;
    if (write(there, &byte, 1) != 1 || read(here, &byte, 1) != 1) _exit(2);
  }
}

static void waits_for_a_process(void) {
  atomic_int *shared = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  if (!fork()) {
    counts_in_registers();
    *shared = 1;
    _exit(0);
  }
  while (!*shared) {}
  wait(NULL);
}

static void waits_for_a_signal(void) {
  signal(SIGUSR1, raise_flag);
  if (!fork()) {
    rest();
    kill(getppid(), SIGUSR1);
    _exit(0);
  }
  while (!flag) {}
  wait(NULL);
}

static int empty_pipe(int *writes) {
  int fd[2];
  if (pipe2(fd, O_NONBLOCK)) _exit(2);
  *writes = fd[1];
  return fd[0];
}

static void waits_for_a_byte(void) {
  int writes, reads = empty_pipe(&writes);
  char byte = 1;
  if (!fork()) {
    rest();
    _exit(write(writes, &byte, 1) != 1);
  }
  while (read(reads, &byte, 1) < 0) {}
  wait(NULL);
}

static void reads_a_file(void) {
  int file = memfd_create("zeros", 0);
  if (ftruncate(file, 150000)) _exit(2);
  for (char byte = 0; read(file, &byte, 1) == 1;) {}
}

// ---- they do not ----

static void does_nothing(void) {
  for (;;) __asm__ volatile("");
}

static void follows_a_ring(void) {
  struct node {
    struct node *volatile next;
  } a, b, c;
  a.next = &b, b.next = &c, c.next = &a;
  for (struct node *n = &a; n; n = n->next) {}
}

static void __attribute__((noinline)) descends(volatile int depth) {
  if (depth > 0) descends(depth - 1);
}

static void calls_functions(void) {
  while (!flag) descends(10), descends(5);
}

static void *takes(void *unused) {
  while (atomic_exchange(&flag, 1)) {}
  return unused;
}

static void waits_for_a_spinlock(void) {
  pthread_t t[] = {start(takes), start(takes), start(takes)};
  for (int i = 0; i < 3; i++) pthread_join(t[i], NULL);
}

static void *waits_for_other(void *unused) {
  while (!other) {}
  return unused;
}

static void two_wait(void) {
  start(waits_for_other);
  while (!flag) {}
}

static void looks_under_a_lock(void) {
  static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
  for (int done = 0; !done; sched_yield()) {
    pthread_mutex_lock(&mutex);
    done = flag;
    pthread_mutex_unlock(&mutex);
  }
}

static void reads_an_empty_pipe(void) {
  int writes, reads = empty_pipe(&writes);
  for (char byte; read(reads, &byte, 1) < 0;) {}
}

static void polls_an_empty_pipe(void) {
  int writes;
  struct pollfd fd = {.fd = empty_pipe(&writes), .events = POLLIN};
  while (!poll(&fd, 1, 0)) {}
}

#define LOOP(name) {#name, name}
static const struct {
  const char *name;
  void (*run)(void);
} loops[] = {LOOP(counts_in_memory), LOOP(counts_in_registers), LOOP(counts_in_floats), LOOP(asks_for_the_time), LOOP(reads_the_clock),
             LOOP(waits_for_an_alarm), LOOP(waits_for_many_alarms), LOOP(waits_for_a_sleeper), LOOP(waits_for_a_timeout),
             LOOP(waits_for_glimpses), LOOP(waits_for_the_network), LOOP(waits_for_a_process), LOOP(waits_for_a_signal),
             LOOP(waits_for_a_byte), LOOP(reads_a_file),
             LOOP(does_nothing), LOOP(follows_a_ring), LOOP(calls_functions), LOOP(waits_for_a_spinlock), LOOP(two_wait),
             LOOP(looks_under_a_lock), LOOP(reads_an_empty_pipe), LOOP(polls_an_empty_pipe)};

int main(int argc, char **argv) {
  for (size_t i = 0; argc == 2 && i < sizeof loops / sizeof *loops; i++) {
    if (strcmp(argv[1], loops[i].name)) continue;
    loops[i].run();
    return 0;
  }
  return 2;
}
