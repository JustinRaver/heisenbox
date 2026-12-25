// Names of Linux system calls on riscv64, which of their arguments is a path, and names of the
// errors that they return.
#ifndef HEISENBOX_SYSCALLS_H
#define HEISENBOX_SYSCALLS_H

#include <stdbool.h>
#include <stdint.h>

enum { TIMERFD_SETTIME = 86, EXIT_GROUP = 94, SETITIMER = 103, TIMER_SETTIME = 110, SOCKET = 198, MUNMAP = 215, MREMAP = 216, CLONE = 220, EXECVE = 221, MMAP = 222, MPROTECT = 226, MADVISE = 233, EXECVEAT = 281, IO_URING_SETUP = 425, CLONE3 = 435 };

typedef struct {
  const char *name;  // null if unknown
  int path;          // index of the argument that is a path, or -1
  int fd;            // index of the argument that is a file descriptor, or -1
  int boring;        // says nothing about the logic of a program
} syscall_t;

syscall_t syscall_info(uint64_t number);

// Whether the kernel may read or write memory of the program for this call in a way that matters to
// the logic of the program.
bool syscall_moves_data(uint64_t number);

// Whether the call takes memory away from the program, or lets it do less with it than before.
// `arg` holds the arguments. `to` is behind the last byte.
bool syscall_takes_memory(uint64_t number, const uint64_t *arg, uint64_t *from, uint64_t *to);

// Whether other memory is found at these addresses after the call than before.
bool syscall_replaces_memory(uint64_t number, const uint64_t *arg, uint64_t result, uint64_t *from, uint64_t *to);
// Whether the kernel may do something for the program later, at a time that nobody can know: when a timer
// rings for the second time, or when a network protocol is tired of waiting.
static inline bool syscall_sets_clocks(uint64_t number, uint64_t first) {
  enum { AF_INET = 2, AF_INET6 = 10 };
  return number == TIMERFD_SETTIME || number == SETITIMER || number == TIMER_SETTIME || number == IO_URING_SETUP ||
         (number == SOCKET && (first == AF_INET || first == AF_INET6));
}

// Whether everything in the kernel is as before after a call with this result.
bool syscall_changes_nothing(uint64_t number, uint64_t result);
const char *error_name(uint64_t result);  // null if the call has not failed, or nobody knows this error

#endif
