// Loops that go round in circles for ever, and others that only look like it: something that is easy
// to overlook brings them to an end.
//   loops NAME
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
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

static pthread_t start(void *(*function)(void *), void *argument) {
  pthread_t t;
  if (pthread_create(&t, NULL, function, argument)) _exit(2);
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

// musl asks the kernel for the time of the last tick. Other libraries find it in memory.
static void reads_the_last_tick(void) {
  const char *vdso = (const char *)getauxval(AT_SYSINFO_EHDR);
  const Elf64_Ehdr *head = (const void *)vdso;
  const Elf64_Phdr *part = (const void *)(vdso + head->e_phoff);
  while (part->p_type != PT_DYNAMIC) part++;
  const Elf64_Sym *symbol = NULL;
  const char *names = NULL;
  for (const Elf64_Dyn *d = (const void *)(vdso + part->p_offset); d->d_tag; d++) {
    if (d->d_tag == DT_SYMTAB) symbol = (const void *)(vdso + d->d_un.d_ptr);
    if (d->d_tag == DT_STRTAB) names = vdso + d->d_un.d_ptr;
  }
  while (strcmp(names + symbol->st_name, "__vdso_clock_gettime")) symbol++;
  int (*get)(clockid_t, struct timespec *) = (int (*)(clockid_t, struct timespec *))(vdso + symbol->st_value);
  struct timespec start, t;
  get(CLOCK_MONOTONIC_COARSE, &start);
  do get(CLOCK_MONOTONIC_COARSE, &t);
  while ((t.tv_sec - start.tv_sec) * 1000 + (t.tv_nsec - start.tv_nsec) / 1000000 < LONG_ENOUGH);
}

static void waits_for_an_alarm(void) {
  signal(SIGALRM, raise_flag);
  setitimer(ITIMER_REAL, &(struct itimerval){.it_value.tv_usec = LONG_ENOUGH * 1000}, NULL);
  while (!flag) {}
}

static void *waits_for_all_alarms(void *unused) {
  while (flag < 6) {}
  return unused;
}

static void waits_for_many_alarms(void) {
  struct timeval often = {.tv_usec = LONG_ENOUGH * 1000 / 4};
  signal(SIGALRM, raise_flag);
  start(waits_for_all_alarms, NULL);
  setitimer(ITIMER_REAL, &(struct itimerval){often, often}, NULL);
  while (flag < 6) {}
}

static void *sleeps(void *unused) {
  rest();
  flag = 1;
  return unused;
}

static void waits_for_a_sleeper(void) {
  start(sleeps, NULL);
  while (!flag) sched_yield();
}

static void *uses_the_processor(void *unused) {  // for so long, all threads together
  clock_nanosleep(CLOCK_PROCESS_CPUTIME_ID, 0, &(struct timespec){.tv_nsec = LONG_ENOUGH * 1000000}, NULL);
  flag = 1;
  return unused;
}

static void waits_for_processor_time(void) {
  start(uses_the_processor, NULL);
  while (!flag) {}
}

static void waits_for_the_limit(void) {
  signal(SIGXCPU, raise_flag);
  if (setrlimit(RLIMIT_CPU, &(struct rlimit){1, 5})) _exit(2);
  while (!flag) {}
}

static void *sleeps_until(void *end) {
  clock_nanosleep(CLOCK_REALTIME, TIMER_ABSTIME, end, NULL);
  flag = 1;
  return NULL;
}

static void waits_with_a_clock_set_back(void) {
  struct timespec now, end;
  clock_gettime(CLOCK_REALTIME, &now);
  end = now;
  end.tv_nsec += 1000000;
  if (end.tv_nsec >= 1000000000) end.tv_sec++, end.tv_nsec -= 1000000000;
  start(sleeps_until, &end);
  sched_yield();
  now.tv_nsec -= LONG_ENOUGH * 1000000;
  if (now.tv_nsec < 0) now.tv_sec--, now.tv_nsec += 1000000000;
  if (clock_settime(CLOCK_REALTIME, &now)) _exit(2);
  while (!flag) {}
}

static void be_urgent(void) {
  struct sched_param real, wanted = {.sched_priority = 10};
  int policy;
  if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &wanted)) _exit(2);
  if (pthread_getschedparam(pthread_self(), &policy, &real) || policy != SCHED_FIFO || real.sched_priority != 10) _exit(2);
}

static void waits_urgently(void) {
  start(sleeps, NULL);
  be_urgent();
  while (!flag) {}
}

static void *works_once_in_a_period(void *unused) {
  struct {
    uint32_t size, policy;
    uint64_t flags;
    int32_t nice;
    uint32_t priority;
    uint64_t runtime, deadline, period;
  } how = {.size = sizeof how, .policy = 6, .runtime = 1000000, .deadline = LONG_ENOUGH * 1000000, .period = LONG_ENOUGH * 1000000};
  if (syscall(SYS_sched_setattr, 0, &how, 0)) _exit(2);
  sched_yield();
  flag = 1;
  return unused;
}

static void waits_for_a_period(void) {
  start(works_once_in_a_period, NULL);
  while (!flag) {}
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
  start(waits_with_a_limit, NULL);
  while (!flag) {}
}

// The kernel takes another kind of timer for this one, which rings some milliseconds too late.
static void *hears_nothing(void *unused) {
  struct timeval limit = {.tv_usec = 2 * LONG_ENOUGH * 1000};
  int fd[2];
  char byte;
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, fd) || setsockopt(fd[0], SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit)) _exit(2);
  if (recv(fd[0], &byte, 1, 0) >= 0) _exit(2);
  flag = 1;
  return unused;
}

static void waits_for_silence(void) {
  start(hears_nothing, NULL);
  while (!flag) {}
}

typedef struct {
  uint64_t data;
  uint32_t key, flags;
  uint16_t operation, priority;
  uint32_t file;
  uint64_t memory, size, offset, reserved;
  uint32_t more_flags, event_file;
} job_t;

static uint64_t context;

static void *wants_two_results(void *unused) {
  uint64_t results[2][4];
  if (syscall(SYS_io_getevents, context, 2, 2, results, &(struct timespec){.tv_nsec = LONG_ENOUGH * 1000000})) _exit(2);
  flag = 1;
  return unused;
}

// The other thread is woken up for nothing and sleeps again, with the same timer.
static void takes_the_results_away(void) {
  char byte;
  uint64_t results[2][4];
  job_t read_zero = {.file = (uint32_t)open("/dev/zero", O_RDONLY), .memory = (uintptr_t)&byte, .size = 1}, *jobs[] = {&read_zero, &read_zero};
  if (syscall(SYS_io_setup, 8, &context)) _exit(2);
  start(wants_two_results, NULL);
  nanosleep(&(struct timespec){.tv_nsec = 1000000}, NULL);
  if (syscall(SYS_io_submit, context, 2, jobs) != 2 || syscall(SYS_io_getevents, context, 0, 2, results, NULL) != 2) _exit(2);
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
  start(blinks, NULL);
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
  pthread_t t[] = {start(takes, NULL), start(takes, NULL), start(takes, NULL)};
  for (int i = 0; i < 3; i++) pthread_join(t[i], NULL);
}

static void *waits_for_other(void *unused) {
  while (!other) {}
  return unused;
}

static void two_wait(void) {
  start(waits_for_other, NULL);
  while (!flag) {}
}

static void one_is_urgent(void) {
  be_urgent();
  two_wait();
}

static void *posts(void *semaphore) {
  sem_post(semaphore);
  return NULL;
}

static void did_not_need_the_time(void) {
  sem_t semaphore;
  struct timespec end;
  clock_gettime(CLOCK_REALTIME, &end);
  end.tv_sec += 60;
  sem_init(&semaphore, 0, 0);
  start(posts, &semaphore);
  if (sem_timedwait(&semaphore, &end)) _exit(2);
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
             LOOP(reads_the_last_tick), LOOP(waits_for_processor_time), LOOP(waits_for_the_limit), LOOP(waits_with_a_clock_set_back),
             LOOP(waits_urgently), LOOP(waits_for_a_period),
             LOOP(waits_for_an_alarm), LOOP(waits_for_many_alarms), LOOP(waits_for_a_sleeper), LOOP(waits_for_a_timeout),
             LOOP(waits_for_silence), LOOP(takes_the_results_away),
             LOOP(waits_for_glimpses), LOOP(waits_for_the_network), LOOP(waits_for_a_process), LOOP(waits_for_a_signal),
             LOOP(waits_for_a_byte), LOOP(reads_a_file),
             LOOP(does_nothing), LOOP(follows_a_ring), LOOP(calls_functions), LOOP(waits_for_a_spinlock), LOOP(two_wait),
             LOOP(one_is_urgent), LOOP(did_not_need_the_time),
             LOOP(looks_under_a_lock), LOOP(reads_an_empty_pipe), LOOP(polls_an_empty_pipe)};

int main(int argc, char **argv) {
  for (size_t i = 0; argc == 2 && i < sizeof loops / sizeof *loops; i++) {
    if (strcmp(argv[1], loops[i].name)) continue;
    loops[i].run();
    return 0;
  }
  return 2;
}
