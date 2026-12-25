// Runs a failing schedule once more under observation and tells what happened: where a thread
// was stopped, what others did to the memory it was working on, and how the program ended.
#ifndef HEISENBOX_EXPLAIN_H
#define HEISENBOX_EXPLAIN_H

#include <stdio.h>

#include "box.h"
#include "names.h"
#include "python.h"

enum step_kind { STEP_ACCESS, STEP_SYSCALL, STEP_STOP, STEP_GO, STEP_SKIPPED, STEP_LINE, STEP_LINES_SKIPPED };

// A block of heap memory.
typedef struct {
  uint64_t size;
  uint32_t maker, freer;   // threads; NOBODY if it was not freed
  trace_t made_at, freed_at;
} piece_t;

typedef struct {
  enum step_kind kind;
  uint32_t thread;         // its index in the list of threads of the story
  enum why why;            // STEP_STOP: at what occasion
  uint64_t delay;          // STEP_STOP: the time that passes at once
  bool not_begun;          // STEP_STOP: none of the thread's own code has run yet
  uint32_t ran[4];         // STEP_GO: the threads that ran meanwhile, in the order in which they began
  uint32_t ran_count;      // may be more than there is room for
  bool says_who_ran;       // STEP_GO: the steps before it do not show that
  uint32_t skipped;        // STEP_SKIPPED: how many accesses are not shown; STEP_LINES_SKIPPED: how many lines
  char call[160];          // STEP_SYSCALL: name, arguments and result
  enum access_kind access;
  uint8_t size;
  bool has_sign;           // the program reads it as a number with a sign
  bool by_kernel;          // the kernel did it for the thread
  uint64_t address, value, old;
  char memory[96];         // name of the memory
  char target[96], old_target[96];  // what the value points to, empty if it is no address
  bool after_free;         // the block was no longer the thread's to use
  trace_t stack;
  bool differs;            // a run that passes reads `expected` here
  uint64_t expected;
  piece_t expected_block;  // if that is an address in a block. Otherwise its size is 0.
  uint64_t expected_offset;
  trace_t writer_stack;    // who had written that; empty if it is not known
  uint32_t writer;         // NOBODY if this thread does not exist here
  script_t script;         // where the thread stood in its Python code; STEP_LINE: what it begins to execute
  char *source;            // STEP_LINE: the text of the line, null if it is not known
  script_t goes_on;        // STEP_LINE: where this thread goes on in a run that passes, if that is somewhere else
} step_t;

typedef struct {
  char name[96];           // the function it started with, or the name it gave itself
  uint32_t number;         // 1 is the first thread of the test, 0 is nobody that matters
  int32_t pid, process;
  int64_t end_code;        // how it ended, as wait() tells it
  uint64_t began;          // when it first ran its own code: NEVER if it did not, 0 if that is not known
  bool alive;              // when the run was over
  bool in_system;          // it waited in the kernel then
  char fault[200];         // what it did to memory that was not there, if that was its end
  trace_t stack;           // where it stood last. Empty if it never began.
  script_t script;         // and in its Python code, if it lives
} actor_t;

#define MOST_PIECES 26

typedef struct {
  outcome_t outcome;
  uint64_t state;          // hash of the whole machine at the end
  actor_t *actors;
  uint32_t actor_count;
  uint32_t culprit;        // the thread that ended the program, NOBODY if it hangs
  uint32_t origin;         // the first thread that made another process fail, which does not happen in a run that passes, or NOBODY
  step_t *steps;
  uint32_t step_count;
  piece_t pieces[MOST_PIECES];  // the blocks that are mentioned in the steps. The first one is called A.
  uint32_t piece_count;
  text_t output;
  bool scripted;           // a Python interpreter ran
} story_t;

story_t *explain(box_t *b, const departures_t *departures);
void story_free(story_t *s);

// For people and for programs. `width` is that of the terminal; `color` turns on ANSI colors.
void story_print(const story_t *s, FILE *out, int width, bool color);
void story_print_json(const story_t *s, FILE *out);
void json_string(FILE *out, const char *text);
const char *outcome_text(const outcome_t *o, char *buffer, size_t size);

#endif
