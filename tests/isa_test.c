// Runs the official tests of the RISC-V instructions, in both versions of the interpreter.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "archive.h"
#include "machine.h"

static bool passes(const char *name, const char *code, size_t size, bool traced) {
  observer_t observer = {0};
  machine_t *m = machine_create(4 << 20);
  memcpy(m->cpu.ram + (2 << 20), code, size);
  m->cpu.pc = RAM_BASE + (2 << 20);
  m->observer = traced ? &observer : NULL;
  enum stop_reason reason = machine_run(m, 3000000);
  if (reason == STOP_EXIT && !m->exit_code) return true;
  printf("FAIL %s%s: stopped with %d, code %lld\n", name, traced ? " (traced)" : "", reason, (long long)m->exit_code);
  return false;
}

int main(int argc, char **argv) {
  text_t tar = {0};
  int tests = 0, failed = 0;
  if (argc != 2 || !read_whole_file(argv[1], &tar)) return 2;
  for (size_t at = 0; at + 512 <= tar.len && tar.data[at];) {
    const char *header = tar.data + at;
    size_t size = strtoul(header + 124, NULL, 8);
    for (int traced = 0; header[156] == '0' && traced < 2; traced++) {
      int status = 0;
      if (!fork()) {
        bool ok = passes(header, header + 512, size, traced);
        fflush(NULL);
        _exit(!ok);
      }
      wait(&status);
      tests++;
      failed += status != 0;
    }
    at += 512 + (size + 511) / 512 * 512;
  }
  printf("instructions: %d tests, %d failed\n", tests, failed);
  return failed || !tests;
}
