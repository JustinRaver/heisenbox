// Names of Linux system calls on riscv64, and which of their arguments is a path.
#ifndef HEISENBOX_SYSCALLS_H
#define HEISENBOX_SYSCALLS_H

#include <stdint.h>

typedef struct {
  const char *name;  // null if unknown
  int path;          // index of the argument that is a path, or -1
  int fd;            // index of the argument that is a file descriptor, or -1
  int boring;        // says nothing about the logic of a program
} syscall_t;

syscall_t syscall_info(uint64_t number);

#endif
