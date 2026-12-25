// Puts a story into words, for people and for programs.
#include <stdlib.h>
#include <string.h>

#include "explain.h"

// ---- words ----

static const char *signal_name(int number) {
  static const char *const names[] = {
      [1] = "SIGHUP", [2] = "SIGINT", [3] = "SIGQUIT", [4] = "SIGILL", [5] = "SIGTRAP", [6] = "SIGABRT",
      [7] = "SIGBUS", [8] = "SIGFPE", [9] = "SIGKILL", [10] = "SIGUSR1", [11] = "SIGSEGV", [12] = "SIGUSR2",
      [13] = "SIGPIPE", [14] = "SIGALRM", [15] = "SIGTERM", [16] = "SIGSTKFLT", [24] = "SIGXCPU", [25] = "SIGXFSZ",
      [26] = "SIGVTALRM", [27] = "SIGPROF", [29] = "SIGIO", [30] = "SIGPWR", [31] = "SIGSYS"};
  return number > 0 && number < (int)(sizeof names / sizeof *names) && names[number] ? names[number] : "a real-time signal";
}

// The guest kernel itself has something to do every few seconds, so its clock goes on.
static bool everyone_waits(const outcome_t *o) { return o->reason == STOP_IDLE || o->quiet > 10000000000; }

const char *outcome_text(const outcome_t *o, char *buffer, size_t size) {
  switch (o->reason) {
    case STOP_EXIT:
      if (o->exit_code & 0x7f) snprintf(buffer, size, "killed by %s", signal_name((int)(o->exit_code & 0x7f)));
      else snprintf(buffer, size, "exit code %d", (int)(o->exit_code >> 8 & 0xff));
      break;
    case STOP_IDLE:
    case STOP_LATE: snprintf(buffer, size, "%s", everyone_waits(o) ? "hangs: every thread waits" : "hangs: not finished when its time was over"); break;
    case STOP_CIRCLE: snprintf(buffer, size, "hangs: goes round in circles"); break;
    case STOP_LIMIT: snprintf(buffer, size, "hangs: still running after %.1f billion instructions", (double)o->instructions / 1e9); break;
    default: snprintf(buffer, size, "the guest system has stopped"); break;
  }
  return buffer;
}

static const char *base_name(const char *path) {
  const char *slash = path ? strrchr(path, '/') : NULL;
  return slash ? slash + 1 : path ? path : "";
}

// The library function that the user's own code has called, without the underscores that
// libraries put before their internal names. The way of a library into the kernel is no such function:
// then it is the system call.
static const char *library_function(const trace_t *t) {
  if (!t->own) return t->system;
  const char *name = t->frame[t->own - 1].function;
  while (name && *name == '_') name++;
  if (name && !strncmp(name, "libc_", 5)) name += 5;
  return name && (!strncmp(name, "syscall", 7) || !strncmp(name, "internal_syscall", 16)) ? t->system : name;
}

static void place_text(const trace_t *t, const char *known, char *out, size_t size) {
  if (!t->count) {
    snprintf(out, size, "?");
    return;
  }
  const frame_t *own = &t->frame[t->own];
  size_t at = 0;
  if (own->file) at += (size_t)snprintf(out, size, "%s:%d", base_name(own->file), own->line);
  if (own->function && at < size) at += (size_t)snprintf(out + at, size - at, "%s%s", at ? " " : "", own->function);
  if (!at) at += (size_t)snprintf(out, size, "%s+0x%llx", base_name(own->object), (unsigned long long)own->offset);
  const char *called = library_function(t);
  if (called && at < size && !(known && !strcmp(called, known))) snprintf(out + at, size - at, ", in %s", called);
}

static void script_text(const script_t *s, char *out, size_t size) {
  snprintf(out, size, "%s:%d %s%s%s", base_name(s->file), s->line, s->function, s->called ? ", in " : "", s->called ? s->called : "");
}

static void line_text(const step_t *s, char *out, size_t size) {
  snprintf(out, size, "%s:%d  %s", base_name(s->script.file), s->script.line, s->source ? s->source : s->script.function);
}

// Four and eight bytes are rather a number with a sign than without one, for the instructions that read them
// are the same. For one and two bytes the instruction tells.
static void value_text(uint64_t v, const step_t *step, const char *target, char *out, size_t room) {
  int64_t s = (int64_t)v;
  if (step->size == 4) s = (int32_t)v;
  if (step->size == 2 && step->has_sign) s = (int16_t)v;
  if (step->size == 1 && step->has_sign) s = (int8_t)v;
  if (*target) snprintf(out, room, "&%s", target);
  else if (s >= -9999999 && s <= 99999999) snprintf(out, room, "%lld", (long long)s);
  else snprintf(out, room, "0x%llx", (unsigned long long)v);
}

static void access_text(const step_t *s, char *out, size_t size) {
  char value[120], old[120];
  value_text(s->value, s, s->target, value, sizeof value);
  value_text(s->old, s, s->old_target, old, sizeof old);
  const char *late = s->after_free ? ", which is freed already" : "";
  if (s->access == ACCESS_READ || s->access == ACCESS_ATOMIC_READ) snprintf(out, size, "reads %s = %s%s", s->memory, value, late);
  else snprintf(out, size, "writes %s = %s (was %s)%s", s->memory, value, old, late);
}

static void delay_text(uint64_t ns, char *out, size_t size) {
  if (ns >= 1000000000) snprintf(out, size, "%.1f s", (double)ns / 1e9);
  else if (ns >= 1000000) snprintf(out, size, "%.0f ms", (double)ns / 1e6);
  else snprintf(out, size, "%.0f us", (double)ns / 1e3);
}

static void stop_text(const step_t *s, char *out, size_t size) {
  static const char *const words[] = {
      [WHY_POINT] = "is stopped before", [WHY_BLOCK] = "could go on now, but is left waiting at",
      [WHY_WAKE] = "is stopped after waking a thread at", [WHY_YIELD] = "gives way at", [WHY_TICK] = "is stopped at"};
  char delay[32];
  const char *what = s->not_begun ? " it begins" : "";
  if (s->delay) {
    delay_text(s->delay, delay, sizeof delay);
    snprintf(out, size, "is stopped for %s before%s", delay, what);
  } else if (!s->stack.count || (s->not_begun && s->why == WHY_BLOCK)) {
    snprintf(out, size, "could begin now, but is left waiting");
  } else {
    snprintf(out, size, "%s%s", s->not_begun ? "is stopped before" : words[s->why], what);
  }
}

static void go_text(const story_t *story, const step_t *s, char *out, size_t size) {
  uint32_t room = sizeof s->ran / sizeof *s->ran;
  size_t at = (size_t)snprintf(out, size, "goes on");
  if (!s->says_who_ran || !s->ran_count) return;
  if (s->ran_count > room) {
    snprintf(out + at, size - at, ", after %u others have run", s->ran_count);
    return;
  }
  at += (size_t)snprintf(out + at, size - at, ", after thread%s ", s->ran_count > 1 ? "s" : "");
  for (uint32_t i = 0; i < s->ran_count && at < size; i++)
    at += (size_t)snprintf(out + at, size - at, "%s%u", !i ? "" : i + 1 < s->ran_count ? ", " : " and ", story->actors[s->ran[i]].number);
  if (at < size) snprintf(out + at, size - at, " %s run", s->ran_count > 1 ? "have" : "has");
}

static void step_text(const story_t *story, const step_t *s, char *out, size_t size) {
  switch (s->kind) {
    case STEP_ACCESS: access_text(s, out, size); break;
    case STEP_SYSCALL: snprintf(out, size, "%s", s->call); break;
    case STEP_STOP: stop_text(s, out, size); break;
    case STEP_GO: go_text(story, s, out, size); break;
    case STEP_SKIPPED: snprintf(out, size, "(%u more uses of %s)", s->skipped, s->memory); break;
    case STEP_LINE: line_text(s, out, size); break;
    case STEP_LINES_SKIPPED: snprintf(out, size, "(%u more lines)", s->skipped); break;
  }
}

static bool has_place(const step_t *s) { return s->stack.count > 0 && !s->not_begun; }

static void step_place(const step_t *s, char *out, size_t size) {
  if (s->script.function) script_text(&s->script, out, size);
  else place_text(&s->stack, s->kind == STEP_SYSCALL ? s->stack.system : NULL, out, size);
}

// ---- for people ----

static const char *paint(bool color, int number) {
  static const char *const codes[] = {"\033[36m", "\033[35m", "\033[33m", "\033[32m", "\033[34m"};
  return color ? codes[number % 5] : "";
}
static const char *plain(bool color) { return color ? "\033[0m" : ""; }
static const char *dim(bool color) { return color ? "\033[2m" : ""; }
static const char *bold(bool color) { return color ? "\033[1m" : ""; }
static const char *red(bool color) { return color ? "\033[1;31m" : ""; }

static const char *actor_text(const story_t *s, uint32_t i, char *out, size_t size) {
  const actor_t *a = &s->actors[i];
  snprintf(out, size, "thread %u%s%s%s", a->number, a->name[0] ? " (" : "", a->name, a->name[0] ? ")" : "");
  return out;
}

typedef struct {
  FILE *out;
  bool color;
  int width;               // of one column, 0 if there is a line per step instead
  uint32_t column_of[16];  // which thread has which column
  int columns;
  uint32_t last;           // who had the last line, if there are no columns
} layout_t;

static int find_column(const layout_t *l, uint32_t thread) {
  for (int i = 0; i < l->columns; i++)
    if (l->column_of[i] == thread) return i;
  return 0;
}

static void put(layout_t *l, const story_t *s, uint32_t thread, const char *style, const char *text) {
  int column = find_column(l, thread);
  if (l->width) {
    fprintf(l->out, "  %*s%s%s%s\n", column * l->width, "", style, text, plain(l->color));
    return;
  }
  char label[160] = "";
  if (thread != l->last) {
    fprintf(l->out, "  %s%s%s\n", paint(l->color, column), actor_text(s, thread, label, sizeof label), plain(l->color));
    l->last = thread;
  }
  fprintf(l->out, "      %s%s%s\n", style, text, plain(l->color));
}

static void put_place(layout_t *l, const story_t *s, const step_t *step) {
  char place[256], line[300];
  step_place(step, place, sizeof place);
  snprintf(line, sizeof line, "    %s", place);
  put(l, s, step->thread, dim(l->color), line);
}

static void expected_text(const step_t *step, char *out, size_t size) {
  char value[100];
  if (step->expected_block.size) snprintf(value, sizeof value, "%s %s block", step->expected_offset ? "an address in" : "the address of", *step->target ? "another" : "a");
  else value_text(step->expected, step, "", value, sizeof value);
  snprintf(out, size, "a run that passes reads %s here", value);
}

// `did` and by whom, in the run that passes.
static void deed_text(const story_t *s, const char *did, uint32_t thread, const trace_t *at, char *out, size_t size) {
  char place[256];
  place_text(at, NULL, place, sizeof place);
  if (thread == NOBODY) snprintf(out, size, "%s by a thread that does not exist here, at %s", did, place);
  else snprintf(out, size, "%s by thread %u at %s", did, s->actors[thread].number, place);
}

static void put_difference(layout_t *l, const story_t *s, const step_t *step) {
  char text[400], line[410];
  expected_text(step, text, sizeof text);
  snprintf(line, sizeof line, "  %s", text);
  put(l, s, step->thread, bold(l->color), line);
  if (step->expected_block.size) {
    deed_text(s, "allocated", step->expected_block.maker, &step->expected_block.made_at, text, sizeof text);
    snprintf(line, sizeof line, "    %s", text);
    put(l, s, step->thread, dim(l->color), line);
  }
  if (!step->writer_stack.count) return;
  deed_text(s, "written", step->writer, &step->writer_stack, text, sizeof text);
  snprintf(line, sizeof line, "    %s", text);
  put(l, s, step->thread, dim(l->color), line);
}

static void put_other_way(layout_t *l, const story_t *s, const step_t *step) {
  char line[300];
  snprintf(line, sizeof line, "  a run that passes goes on with %s:%d here", base_name(step->goes_on.file), step->goes_on.line);
  put(l, s, step->thread, bold(l->color), line);
}

static void print_steps(const story_t *s, FILE *out, int width, bool color) {
  layout_t l = {.out = out, .color = color, .last = NOBODY};
  for (uint32_t i = 0; i < s->step_count && l.columns < 16; i++) {
    bool known = false;
    for (int c = 0; c < l.columns; c++) known |= l.column_of[c] == s->steps[i].thread;
    if (!known) l.column_of[l.columns++] = s->steps[i].thread;
  }
  if (l.columns && width / l.columns >= 40) l.width = width / l.columns > 56 ? 56 : width / l.columns;

  if (l.width) {
    fprintf(out, "  ");
    for (int c = 0; c < l.columns; c++) {
      char name[160];
      actor_text(s, l.column_of[c], name, sizeof name);
      if ((int)strlen(name) > l.width - 2) strcpy(name + l.width - 5, "...");
      fprintf(out, "%s%-*s%s", paint(color, c), c + 1 < l.columns ? l.width : 0, name, plain(color));
    }
    fprintf(out, "\n");
  }
  for (uint32_t i = 0; i < s->step_count; i++) {
    const step_t *step = &s->steps[i];
    bool switches = step->kind == STEP_STOP || step->kind == STEP_GO;
    char text[300], line[320];
    step_text(s, step, text, sizeof text);
    snprintf(line, sizeof line, "%s%s", step->kind == STEP_STOP ? "|| " : step->kind == STEP_GO ? "|> " : "", text);
    put(&l, s, step->thread, switches ? bold(color) : step->kind == STEP_SKIPPED || step->kind == STEP_LINES_SKIPPED ? dim(color) : "", line);
    if (has_place(step)) put_place(&l, s, step);
    if (step->differs) put_difference(&l, s, step);
    if (step->goes_on.file) put_other_way(&l, s, step);
  }
}

static void print_pieces(const story_t *s, FILE *out) {
  char place[256];
  for (uint32_t i = 0; i < s->piece_count; i++) {
    const piece_t *p = &s->pieces[i];
    place_text(&p->made_at, NULL, place, sizeof place);
    fprintf(out, "%s  block %c: %llu bytes, allocated by thread %u at %s\n", i ? "" : "\n", 'A' + (int)i, (unsigned long long)p->size,
            s->actors[p->maker].number, place);
    if (p->freer == NOBODY) continue;
    place_text(&p->freed_at, NULL, place, sizeof place);
    fprintf(out, "           freed by thread %u at %s\n", s->actors[p->freer].number, place);
  }
}

static void print_stack(const trace_t *t, uint32_t from, FILE *out, const char *indent) {
  uint32_t most = t->count;
  // How a library came to main() or to the function of a thread helps nobody.
  while (most > t->own + 1 && t->frame[most - 1].source != OWN_SOURCE) most--;
  for (uint32_t i = from; i < most; i++) {
    const frame_t *f = &t->frame[i];
    fprintf(out, "%s%s", indent, f->function ? f->function : "?");
    if (f->file) fprintf(out, "  %s:%d", f->source == OWN_SOURCE ? f->file : base_name(f->file), f->line);
    else fprintf(out, "  %s+0x%llx", base_name(f->object), (unsigned long long)f->offset);
    fprintf(out, "\n");
  }
}

static uint32_t actor_number(const story_t *s, uint32_t number) {
  for (uint32_t i = 0; i < s->actor_count; i++)
    if (s->actors[i].number == number) return i;
  return NOBODY;
}

// What became of a thread: it ended the program, or it was still there when the program hung.
// Returns false if there is nothing to say.
static bool end_text(const story_t *s, uint32_t i, char *out, size_t size) {
  const actor_t *a = &s->actors[i];
  if (i == s->culprit || i == s->origin) {
    int signal = (int)(a->end_code & 0x7f);
    if (signal) snprintf(out, size, "is killed by %s%s%s", signal_name(signal), *a->fault ? ": " : "", a->fault);
    else snprintf(out, size, "ends %s with exit code %d", i == s->culprit ? "the program" : "its process", (int)(a->end_code >> 8 & 0xff));
    return true;
  }
  if (s->culprit != NOBODY || s->outcome.reason == STOP_EXIT || !a->alive) return false;
  if (a->script.function) {
    snprintf(out, size, "%s at", a->in_system ? "waits" : "runs");
    return true;
  }
  const char *called = library_function(&a->stack);
  snprintf(out, size, "%s %s", a->in_system ? "waits in" : "runs in", called ? called : "its own code");
  return true;
}

static void print_failure(const story_t *s, uint32_t i, FILE *out, bool color) {
  char name[160], text[300];
  const trace_t *stack = &s->actors[i].stack;
  end_text(s, i, text, sizeof text);
  fprintf(out, "  %s%s %s%s\n", red(color), actor_text(s, i, name, sizeof name), text, plain(color));
  if (stack->count && stack->frame[stack->own].file) print_stack(stack, 0, out, "    ");
}

static void print_end(const story_t *s, FILE *out, bool color) {
  char name[160], text[300];
  if (s->origin != NOBODY) print_failure(s, s->origin, out, color);
  if (s->culprit != NOBODY) {
    print_failure(s, s->culprit, out, color);
  } else if (s->outcome.reason != STOP_EXIT) {
    const char *state = s->outcome.reason == STOP_CIRCLE  ? "Nothing changes any more, in whatever order they run:"
                        : s->outcome.reason == STOP_LIMIT ? "When it was stopped:"
                        : everyone_waits(&s->outcome)     ? "Every thread waits:"
                                                          : "When its time was over:";
    fprintf(out, "  %s%s%s\n", red(color), state, plain(color));
    for (uint32_t number = 1; number <= s->actor_count; number++) {
      uint32_t i = actor_number(s, number);
      if (i == NOBODY || i == s->origin || !end_text(s, i, text, sizeof text)) continue;
      const actor_t *a = &s->actors[i];
      fprintf(out, "  %s %s\n", actor_text(s, i, name, sizeof name), text);
      if (a->script.function) {
        script_text(&a->script, text, sizeof text);
        fprintf(out, "    %s\n", text);
      } else {
        print_stack(&a->stack, a->stack.own, out, "    ");
      }
    }
  }
}

static void print_output(const text_t *output, FILE *out) {
  enum { MOST_LINES = 12, LONGEST_LINE = 400 };
  size_t from = output->len, lines = 0;
  for (; from > 0; from--)
    if (output->data[from - 1] == '\n' && from < output->len && ++lines == MOST_LINES) break;
  if (from) fprintf(out, "    ...\n");
  while (from < output->len) {
    const char *line = output->data + from, *end = memchr(line, '\n', output->len - from);
    size_t length = end ? (size_t)(end - line) : output->len - from, shown = length < LONGEST_LINE ? length : LONGEST_LINE;
    while (shown < length && shown > 0 && (line[shown] & 0xc0) == 0x80) shown--;  // no half characters
    fprintf(out, "    ");
    for (size_t i = 0; i < shown; i++) fputc(line[i] ? line[i] : ' ', out);
    fprintf(out, "%s\n", shown < length ? "..." : "");
    from += length + 1;
  }
}

void story_print(const story_t *s, FILE *out, int width, bool color) {
  print_steps(s, out, width, color);
  print_pieces(s, out);
  if (s->step_count) fprintf(out, "\n");
  print_end(s, out, color);
  if (!s->output.len) return;
  fprintf(out, "\n  %sOutput of this run%s\n", dim(color), plain(color));
  print_output(&s->output, out);
}

// ---- for programs ----

// The length of the UTF-8 character at the beginning, or 0 if it is none.
static size_t character_length(const unsigned char *p, size_t left) {
  size_t length = *p < 0x80 ? 1 : *p >= 0xc2 && *p < 0xe0 ? 2 : (*p & 0xf0) == 0xe0 ? 3 : *p >= 0xf0 && *p < 0xf5 ? 4 : 0;
  if (length > left) return 0;
  for (size_t i = 1; i < length; i++)
    if ((p[i] & 0xc0) != 0x80) return 0;
  if ((*p == 0xe0 && p[1] < 0xa0) || (*p == 0xed && p[1] >= 0xa0) || (*p == 0xf0 && p[1] < 0x90) || (*p == 0xf4 && p[1] >= 0x90)) return 0;
  return length;
}

static void json_text(FILE *out, const char *text, size_t size) {
  fputc('"', out);
  for (size_t at = 0, length; at < size; at += length ? length : 1) {
    const unsigned char *p = (const unsigned char *)text + at;
    length = character_length(p, size - at);
    if (!length) fprintf(out, "\\ufffd");
    else if (*p == '"' || *p == '\\') fprintf(out, "\\%c", *p);
    else if (*p == '\n') fprintf(out, "\\n");
    else if (*p < 0x20 || *p == 0x7f) fprintf(out, "\\u%04x", *p);
    else fwrite(p, 1, length, out);
  }
  fputc('"', out);
}

void json_string(FILE *out, const char *text) {
  if (text) json_text(out, text, strlen(text));
  else fprintf(out, "null");
}

static void json_place(FILE *out, const char *key, const trace_t *t, const script_t *script) {
  char place[256];
  if (script && script->function) script_text(script, place, sizeof place);
  else place_text(t, NULL, place, sizeof place);
  fprintf(out, ",\"%s\":", key);
  json_string(out, place);
}

static void json_stack(FILE *out, const trace_t *t) {
  fprintf(out, "[");
  for (uint32_t i = 0; i < t->count; i++) {
    const frame_t *f = &t->frame[i];
    fprintf(out, "%s{\"function\":", i ? "," : "");
    json_string(out, f->function);
    fprintf(out, ",\"file\":");
    json_string(out, f->file);
    fprintf(out, ",\"line\":%d,\"object\":", f->line);
    json_string(out, f->object);
    fprintf(out, ",\"offset\":%llu}", (unsigned long long)f->offset);
  }
  fprintf(out, "]");
}

static void json_script(FILE *out, const char *key, const script_t *s) {
  fprintf(out, ",\"%s\":", key);
  if (!s->function) {
    fprintf(out, "null");
    return;
  }
  fprintf(out, "{\"file\":");
  json_string(out, s->file);
  fprintf(out, ",\"line\":%d,\"function\":", s->line);
  json_string(out, s->function);
  if (s->called) fprintf(out, ",\"called\":"), json_string(out, s->called);
  fprintf(out, "}");
}

void story_print_json(const story_t *s, FILE *out) {
  static const char *const kinds[] = {"access", "system-call", "stop", "continue", "skipped", "line", "skipped-lines"};
  static const char *const whys[] = {"forced", "passed-over", "woke-another", "yield", "tick"};
  static const char *const accesses[] = {"read", "write", "atomic-read", "atomic"};
  char text[300];
  fprintf(out, "{\"outcome\":");
  json_string(out, outcome_text(&s->outcome, text, sizeof text));
  fprintf(out, ",\"signal\":%d,\"exit_code\":%d,\"hangs\":%s,\"threads\":[", s->outcome.reason == STOP_EXIT ? (int)(s->outcome.exit_code & 0x7f) : 0,
          s->outcome.reason == STOP_EXIT ? (int)(s->outcome.exit_code >> 8 & 0xff) : 0, s->outcome.reason == STOP_EXIT ? "false" : "true");
  for (uint32_t number = 1; number <= s->actor_count; number++) {
    uint32_t i = actor_number(s, number);
    if (i == NOBODY) continue;
    const actor_t *a = &s->actors[i];
    fprintf(out, "%s{\"thread\":%u,\"name\":", number > 1 ? "," : "", number);
    json_string(out, a->name);
    fprintf(out, ",\"process\":%d,\"alive\":%s,\"waits\":%s,\"ends_the_program\":%s,\"stack\":", a->process,
            a->alive ? "true" : "false", a->alive && a->in_system ? "true" : "false", i == s->culprit ? "true" : "false");
    json_stack(out, &a->stack);
    if (end_text(s, i, text, sizeof text)) {
      fprintf(out, ",\"text\":");
      json_string(out, text);
      if (a->stack.count) json_place(out, "place", &a->stack, &a->script);
    }
    if (s->scripted) json_script(out, "script", &a->script);
    fprintf(out, "}");
  }
  fprintf(out, "],\"steps\":[");
  for (uint32_t i = 0; i < s->step_count; i++) {
    const step_t *t = &s->steps[i];
    fprintf(out, "%s{\"step\":\"%s\",\"thread\":%u,\"text\":", i ? "," : "", kinds[t->kind], s->actors[t->thread].number);
    step_text(s, t, text, sizeof text);
    json_string(out, text);
    if (has_place(t)) json_place(out, "place", &t->stack, &t->script);
    if (t->kind == STEP_STOP) fprintf(out, ",\"reason\":\"%s\",\"delay_ns\":%llu", whys[t->why], (unsigned long long)t->delay);
    if (t->kind == STEP_SYSCALL) fprintf(out, ",\"call\":"), json_string(out, t->call);
    if (t->kind == STEP_SKIPPED) fprintf(out, ",\"count\":%u,\"memory\":", t->skipped), json_string(out, t->memory);
    if (t->kind == STEP_LINES_SKIPPED) fprintf(out, ",\"count\":%u", t->skipped);
    if (t->kind == STEP_LINE) fprintf(out, ",\"source\":"), json_string(out, t->source);
    if (t->goes_on.file) json_script(out, "passing_run_goes_on", &t->goes_on);
    if (t->kind == STEP_ACCESS) {
      fprintf(out, ",\"access\":\"%s\",\"memory\":", accesses[t->access]);
      json_string(out, t->memory);
      fprintf(out, ",\"address\":%llu,\"size\":%u,\"value\":%llu,\"old\":%llu,\"after_free\":%s", (unsigned long long)t->address, t->size,
              (unsigned long long)t->value, (unsigned long long)t->old, t->after_free ? "true" : "false");
      if (t->by_kernel) fprintf(out, ",\"by_kernel\":true");
      if (*t->target) fprintf(out, ",\"points_to\":"), json_string(out, t->target);
      if (*t->old_target) fprintf(out, ",\"old_pointed_to\":"), json_string(out, t->old_target);
      if (t->differs) {
        fprintf(out, ",\"expected\":{\"value\":%llu,\"written_by\":%u,\"stack\":", (unsigned long long)t->expected,
                t->writer == NOBODY ? 0 : s->actors[t->writer].number);
        json_stack(out, &t->writer_stack);
        expected_text(t, text, sizeof text);
        fprintf(out, ",\"text\":");
        json_string(out, text);
        if (t->writer_stack.count) json_place(out, "place", &t->writer_stack, NULL);
        const piece_t *block = &t->expected_block;
        if (block->size) {
          fprintf(out, ",\"block\":{\"size\":%llu,\"allocated_by\":%u,\"stack\":", (unsigned long long)block->size,
                  block->maker == NOBODY ? 0 : s->actors[block->maker].number);
          json_stack(out, &block->made_at);
          json_place(out, "place", &block->made_at, NULL);
          fprintf(out, "}");
        }
        fprintf(out, "}");
      }
    }
    if (has_place(t)) {
      fprintf(out, ",\"stack\":");
      json_stack(out, &t->stack);
    }
    if (s->scripted) json_script(out, "script", &t->script);
    fprintf(out, "}");
  }
  fprintf(out, "],\"blocks\":[");
  for (uint32_t i = 0; i < s->piece_count; i++) {
    const piece_t *p = &s->pieces[i];
    fprintf(out, "%s{\"name\":\"%c\",\"size\":%llu,\"allocated_by\":%u,\"stack\":", i ? "," : "", 'A' + (int)i,
            (unsigned long long)p->size, s->actors[p->maker].number);
    json_stack(out, &p->made_at);
    json_place(out, "place", &p->made_at, NULL);
    if (p->freer != NOBODY) {
      fprintf(out, ",\"freed_by\":%u,\"freed_stack\":", s->actors[p->freer].number);
      json_stack(out, &p->freed_at);
      json_place(out, "freed_place", &p->freed_at, NULL);
    }
    fprintf(out, "}");
  }
  fprintf(out, "],\"output\":");
  json_text(out, s->output.len ? s->output.data : "", s->output.len);
  fprintf(out, ",\"state\":\"%016llx\"}", (unsigned long long)s->state);
}
