// Runs a failing schedule once more under observation and tells what happened: where a thread
// was stopped, what others did to the memory it was working on, and how the program ended.
#ifndef HEISENBOX_EXPLAIN_H
#define HEISENBOX_EXPLAIN_H

#include <stdio.h>

#include "explore.h"
#include "symbols.h"

#define MAX_FRAMES 24

typedef struct {
  char *function;          // null if unknown
  char *file;              // source file, null if unknown
  int line;
  char *object;            // the program or library, as the guest sees it
  uint64_t offset;         // in that file
} frame_t;

typedef struct {
  frame_t frame[MAX_FRAMES];  // innermost first
  uint32_t count;
  uint32_t own;            // the first one with source lines: most likely the user's own code
} trace_t;

enum step_kind { STEP_ACCESS, STEP_SYSCALL, STEP_STOP, STEP_GO, STEP_SKIPPED };

typedef struct {
  enum step_kind kind;
  uint32_t thread;         // its index in the list of threads of the story
  enum why why;            // STEP_STOP: at what occasion
  uint64_t delay;          // STEP_STOP: the time that passes at once
  uint32_t skipped;        // STEP_SKIPPED: how many accesses are not shown
  char call[160];          // STEP_SYSCALL: name, arguments and result
  enum access_kind access;
  uint8_t size;
  uint64_t address, value, old;
  char memory[96];         // name of the memory
  trace_t stack;
  bool differs;            // a run that passes reads `expected` here, written by `writer`
  uint64_t expected;
  uint32_t writer;         // NOBODY if the value was there from the start
  trace_t writer_stack;
} step_t;

typedef struct {
  char name[96];           // the function it started with, or the name it gave itself
  uint32_t number;         // 1 is the first thread of the test
  int32_t pid, process;
  bool alive;              // when the run was over
  bool in_system;          // it waited in the kernel then
  int signal;              // it was ended by this signal, 0 if not
  trace_t stack;          // where it stood last
} actor_t;

typedef struct {
  outcome_t outcome;
  actor_t *actors;
  uint32_t actor_count;
  uint32_t culprit;        // the thread that ended the program, NOBODY if it hangs
  step_t *steps;
  uint32_t step_count;
  char *output;
} story_t;

story_t *explain(box_t *b, const departures_t *departures);
void story_free(story_t *s);

// For people and for programs. `width` is that of the terminal; `color` turns on ANSI colors.
void story_print(const story_t *s, FILE *out, int width, bool color);
void story_print_json(const story_t *s, FILE *out);
void json_string(FILE *out, const char *text);
const char *outcome_text(const outcome_t *o, char *buffer, size_t size);

#endif
