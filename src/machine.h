// The machine around the processor: memory, a clock, and the calls with which the guest
// kernel talks to the box. It has no devices: nothing ever arrives from outside.
#ifndef HEISENBOX_MACHINE_H
#define HEISENBOX_MACHINE_H

#include "cpu.h"
#include "schedule.h"

enum access_kind { ACCESS_READ = 0, ACCESS_WRITE = 1, ACCESS_ATOMIC_READ = 2, ACCESS_ATOMIC = 3 };

enum stop_reason {
  STOP_NONE,
  STOP_LIMIT,     // the instruction limit was reached
  STOP_LATE,      // the time limit was reached, on the machine's clock
  STOP_START,     // the guest is about to run the program under test
  STOP_EXIT,      // the program under test has ended
  STOP_POWEROFF,
  STOP_REBOOT,    // also what a guest kernel does after a panic
  STOP_IDLE,      // every thread waits, and nothing will ever wake one
  STOP_CIRCLE,    // the threads that can run repeat the same for ever, see circle.h
};

typedef struct {
  char *data;
  size_t len, cap;
} text_t;

enum { TEXT_CONSOLE, TEXT_OUTPUT, TEXT_FILE, TEXTS };

typedef struct {
  uint64_t pc, va;
  uint64_t value, old;    // after and before; the same for a read
  uint8_t size, kind;
  bool has_sign;          // a read that takes the highest bit for the sign
  bool by_kernel;         // the kernel does it for the program. Then `pc` means nothing.
} access_t;

// Sees what programs do while the machine runs in traced mode. Any part may be null.
typedef struct observer observer_t;
struct observer {
  void (*access)(observer_t *o, machine_t *m, const access_t *a);
  void (*fault)(observer_t *o, machine_t *m);    // user code cannot go on, see trap_cause and trap_value
  void (*syscall)(observer_t *o, machine_t *m, uint64_t pc);
  void (*resumed)(observer_t *o, machine_t *m);  // the kernel goes back to user code
  // back is 0 for a return, and the target itself if the last call goes on to there.
  void (*call)(observer_t *o, machine_t *m, uint64_t target, uint64_t back);
  void (*choice)(observer_t *o, machine_t *m, const choice_t *choice);
  void (*event)(observer_t *o, machine_t *m, const uint64_t *arg);  // see enum event
};

// A file in the memory of some process: with code, or shared with others.
typedef struct {
  int32_t process;
  uint32_t path;          // index into paths; NO_PATH marks the moment of an exec
  uint64_t start, end, offset;
  bool code;
} mapping_t;
#define NO_PATH UINT32_MAX

struct machine {
  cpu_t cpu;
  uint64_t warp;          // machine time minus instructions executed: the waiting that was skipped
  uint64_t timer;         // machine time of the next timer interrupt
  uint64_t deadline;      // machine time at which to give up
  uint64_t clock_page;    // physical address of the memory where programs find the time of the last tick

  bool stop_now;
  enum stop_reason reason;
  int64_t exit_code;

  schedule_t schedule;
  observer_t *observer;

  text_t text[TEXTS];
  int echo_fd;            // console output is copied here when this is not negative
  const char *input;      // what the agent reads
  size_t input_len, input_at;

  mapping_t *mappings;
  uint32_t mapping_count, mapping_cap;
  char **paths;
  uint32_t path_count;
};

typedef struct {
  const void *kernel, *initrd;
  size_t kernel_size, initrd_size;
  const char *cmdline;
  uint64_t seed;
} machine_config_t;

#define LEAST_MEMORY (128ull << 20)
#define MOST_MEMORY (64ull << 30)

// `ram_size` lies between these two and is a multiple of PAGE_SIZE.
machine_t *machine_create(uint64_t ram_size);
bool machine_boot(machine_t *m, const machine_config_t *config);

// Runs until the instruction count reaches `limit` or something stops the machine.
enum stop_reason machine_run(machine_t *m, uint64_t limit);
void machine_stop(machine_t *m, enum stop_reason reason);

// Remembers this moment. Afterwards machine_restore returns to it, as often as needed.
typedef struct snapshot snapshot_t;
snapshot_t *machine_snapshot(machine_t *m);
void machine_restore(machine_t *m, const snapshot_t *s);

uint64_t machine_hash(const machine_t *m);
void text_append(text_t *t, const char *data, size_t len);

static inline uint64_t machine_time(const machine_t *m) { return m->cpu.icount + m->warp; }

// Called by the processor and the scheduler.
void machine_sbi_call(machine_t *m);
void machine_user_access(cpu_t *c, const access_t *a);
void machine_user_fault(cpu_t *c);
void machine_user_call(cpu_t *c, uint64_t target, uint64_t back);
void machine_user_syscall(cpu_t *c, uint64_t pc);
void machine_user_resumed(cpu_t *c);
void machine_program_started(machine_t *m, const thread_t *t);
void machine_program_mapped(machine_t *m, const thread_t *t, uint64_t start, uint64_t end, uint64_t offset, uint64_t path);

#endif
