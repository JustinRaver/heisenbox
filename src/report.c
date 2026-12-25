// Puts a story into words, for people and for programs.
#include <stdlib.h>
#include <string.h>

#include "explain.h"

// ---- words ----

static const char *signal_name(int number) {
  static const char *const names[] = {
      [1] = "SIGHUP", [2] = "SIGINT", [3] = "SIGQUIT", [4] = "SIGILL", [5] = "SIGTRAP", [6] = "SIGABRT",
      [7] = "SIGBUS", [8] = "SIGFPE", [9] = "SIGKILL", [10] = "SIGUSR1", [11] = "SIGSEGV", [12] = "SIGUSR2",
      [13] = "SIGPIPE", [14] = "SIGALRM", [15] = "SIGTERM"};
  return number > 0 && number <= 15 ? names[number] : "a signal";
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
// libraries put before their internal names.
static const char *library_function(const trace_t *t) {
  if (!t->own) return NULL;
  const char *name = t->frame[t->own - 1].function;
  while (name && *name == '_') name++;
  return name;
}

static void place_text(const trace_t *t, char *out, size_t size) {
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
  if (called && at < size) snprintf(out + at, size - at, ", in %s", called);
}

static void script_text(const script_t *s, char *out, size_t size) {
  snprintf(out, size, "%s:%d %s", base_name(s->file), s->line, s->function);
}

static void value_text(uint64_t v, uint8_t size, const char *target, char *out, size_t room) {
  int64_t s = size == 8 ? (int64_t)v : size == 4 ? (int32_t)v : size == 2 ? (int16_t)v : (int8_t)v;
  if (*target) snprintf(out, room, "0x%llx <%s>", (unsigned long long)v, target);
  else if (s >= -9999999 && s <= 99999999) snprintf(out, room, "%lld", (long long)s);
  else snprintf(out, room, "0x%llx", (unsigned long long)(size == 8 ? v : v & 0xffffffff));
}

static void access_text(const step_t *s, char *out, size_t size) {
  char value[120], old[120];
  value_text(s->value, s->size, s->target, value, sizeof value);
  value_text(s->old, s->size, s->old_target, old, sizeof old);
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
  if (s->delay) {
    delay_text(s->delay, delay, sizeof delay);
    snprintf(out, size, "is stopped for %s before", delay);
  } else {
    snprintf(out, size, "%s", words[s->why]);
  }
}

static void step_text(const step_t *s, char *out, size_t size) {
  switch (s->kind) {
    case STEP_ACCESS: access_text(s, out, size); break;
    case STEP_SYSCALL: snprintf(out, size, "%s", s->call); break;
    case STEP_STOP: stop_text(s, out, size); break;
    case STEP_GO: snprintf(out, size, "goes on"); break;
    case STEP_SKIPPED: snprintf(out, size, "(%u more uses of %s)", s->skipped, s->memory); break;
  }
}

static bool has_place(const step_t *s) { return s->kind != STEP_GO && s->kind != STEP_SKIPPED; }

static void step_place(const step_t *s, char *out, size_t size) {
  if (s->script.function) script_text(&s->script, out, size);
  else place_text(&s->stack, out, size);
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
  char value[32];
  value_text(step->expected, step->size, "", value, sizeof value);
  snprintf(out, size, "a run that passes reads %s here", value);
}

static void put_difference(layout_t *l, const story_t *s, const step_t *step) {
  char text[100], place[256], line[400];
  expected_text(step, text, sizeof text);
  snprintf(line, sizeof line, "  %s", text);
  put(l, s, step->thread, bold(l->color), line);
  if (step->writer == NOBODY) return;
  place_text(&step->writer_stack, place, sizeof place);
  snprintf(line, sizeof line, "    written by thread %u at %s", s->actors[step->writer].number, place);
  put(l, s, step->thread, dim(l->color), line);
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
    step_text(step, text, sizeof text);
    snprintf(line, sizeof line, "%s%s", step->kind == STEP_STOP ? "|| " : step->kind == STEP_GO ? "|> " : "", text);
    put(&l, s, step->thread, switches ? bold(color) : step->kind == STEP_SKIPPED ? dim(color) : "", line);
    if (has_place(step)) put_place(&l, s, step);
    if (step->differs) put_difference(&l, s, step);
  }
}

static void print_pieces(const story_t *s, FILE *out) {
  char place[256];
  for (uint32_t i = 0; i < s->piece_count; i++) {
    const piece_t *p = &s->pieces[i];
    place_text(&p->made_at, place, sizeof place);
    fprintf(out, "%s  block %c: %llu bytes, allocated by thread %u at %s\n", i ? "" : "\n", 'A' + (int)i, (unsigned long long)p->size,
            s->actors[p->maker].number, place);
    if (p->freer == NOBODY) continue;
    place_text(&p->freed_at, place, sizeof place);
    fprintf(out, "           freed by thread %u at %s\n", s->actors[p->freer].number, place);
  }
}

static void print_stack(const trace_t *t, uint32_t from, FILE *out, const char *indent) {
  uint32_t most = t->count;
  // How a library came to main() or to the function of a thread helps nobody.
  while (most > t->own + 1 && (!t->frame[most - 1].file || t->frame[most - 1].library)) most--;
  for (uint32_t i = from; i < most; i++) {
    const frame_t *f = &t->frame[i];
    fprintf(out, "%s%s", indent, f->function ? f->function : "?");
    if (f->file) fprintf(out, "  %s:%d", f->library ? base_name(f->file) : f->file, f->line);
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
  char how[80];
  if (i == s->culprit) {
    if (s->outcome.exit_code & 0x7f) snprintf(out, size, "is killed by %s", signal_name((int)(s->outcome.exit_code & 0x7f)));
    else snprintf(out, size, "ends the program with %s", outcome_text(&s->outcome, how, sizeof how));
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

static void print_end(const story_t *s, FILE *out, bool color) {
  char name[160], text[160];
  if (s->culprit != NOBODY) {
    end_text(s, s->culprit, text, sizeof text);
    fprintf(out, "  %s%s %s%s\n", red(color), actor_text(s, s->culprit, name, sizeof name), text, plain(color));
    const trace_t *stack = &s->actors[s->culprit].stack;
    if (stack->count && stack->frame[stack->own].file) print_stack(stack, 0, out, "    ");
  } else if (s->outcome.reason != STOP_EXIT) {
    const char *state = s->outcome.reason == STOP_LIMIT ? "When it was stopped:"
                        : everyone_waits(&s->outcome)   ? "Every thread waits:"
                                                        : "When its time was over:";
    fprintf(out, "  %s%s%s\n", red(color), state, plain(color));
    for (uint32_t number = 1; number <= s->actor_count; number++) {
      uint32_t i = actor_number(s, number);
      if (i == NOBODY || !end_text(s, i, text, sizeof text)) continue;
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

void story_print(const story_t *s, FILE *out, int width, bool color) {
  print_steps(s, out, width, color);
  print_pieces(s, out);
  if (s->step_count) fprintf(out, "\n");
  print_end(s, out, color);
  if (!s->output[0]) return;
  fprintf(out, "\n  %sOutput of this run%s\n", dim(color), plain(color));
  const char *tail = s->output;
  size_t len = strlen(tail), lines = 0;
  for (size_t i = len; i-- > 0 && lines < 13;)
    if (tail[i] == '\n' && ++lines == 13) tail += i + 1;
  if (tail != s->output) fprintf(out, "    ...\n");
  while (*tail) {
    const char *end = strchr(tail, '\n');
    fprintf(out, "    %.*s\n", (int)(end ? end - tail : (long)strlen(tail)), tail);
    tail = end ? end + 1 : tail + strlen(tail);
  }
}

// ---- for programs ----

void json_string(FILE *out, const char *text) {
  if (!text) {
    fprintf(out, "null");
    return;
  }
  fputc('"', out);
  for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
    if (*p == '"' || *p == '\\') fprintf(out, "\\%c", *p);
    else if (*p == '\n') fprintf(out, "\\n");
    else if (*p < 0x20 || *p == 0x7f) fprintf(out, "\\u%04x", *p);
    else fputc(*p, out);
  }
  fputc('"', out);
}

static void json_place(FILE *out, const char *key, const trace_t *t, const script_t *script) {
  char place[256];
  if (script && script->function) script_text(script, place, sizeof place);
  else place_text(t, place, sizeof place);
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

static void json_script(FILE *out, const script_t *s) {
  fprintf(out, ",\"script\":");
  if (!s->function) {
    fprintf(out, "null");
    return;
  }
  fprintf(out, "{\"file\":");
  json_string(out, s->file);
  fprintf(out, ",\"line\":%d,\"function\":", s->line);
  json_string(out, s->function);
  fprintf(out, "}");
}

void story_print_json(const story_t *s, FILE *out) {
  static const char *const kinds[] = {"access", "system-call", "stop", "continue", "skipped"};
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
      json_place(out, "place", &a->stack, &a->script);
    }
    if (s->scripted) json_script(out, &a->script);
    fprintf(out, "}");
  }
  fprintf(out, "],\"steps\":[");
  for (uint32_t i = 0; i < s->step_count; i++) {
    const step_t *t = &s->steps[i];
    fprintf(out, "%s{\"step\":\"%s\",\"thread\":%u,\"text\":", i ? "," : "", kinds[t->kind], s->actors[t->thread].number);
    step_text(t, text, sizeof text);
    json_string(out, text);
    if (has_place(t)) json_place(out, "place", &t->stack, &t->script);
    if (t->kind == STEP_STOP) fprintf(out, ",\"reason\":\"%s\",\"delay_ns\":%llu", whys[t->why], (unsigned long long)t->delay);
    if (t->kind == STEP_SYSCALL) fprintf(out, ",\"call\":"), json_string(out, t->call);
    if (t->kind == STEP_SKIPPED) fprintf(out, ",\"count\":%u,\"memory\":", t->skipped), json_string(out, t->memory);
    if (t->kind == STEP_ACCESS) {
      fprintf(out, ",\"access\":\"%s\",\"memory\":", accesses[t->access]);
      json_string(out, t->memory);
      fprintf(out, ",\"address\":%llu,\"size\":%u,\"value\":%llu,\"old\":%llu,\"after_free\":%s", (unsigned long long)t->address, t->size,
              (unsigned long long)t->value, (unsigned long long)t->old, t->after_free ? "true" : "false");
      if (*t->target) fprintf(out, ",\"points_to\":"), json_string(out, t->target);
      if (*t->old_target) fprintf(out, ",\"old_pointed_to\":"), json_string(out, t->old_target);
      if (t->differs) {
        fprintf(out, ",\"expected\":{\"value\":%llu,\"written_by\":%u,\"stack\":", (unsigned long long)t->expected,
                t->writer == NOBODY ? 0 : s->actors[t->writer].number);
        json_stack(out, &t->writer_stack);
        expected_text(t, text, sizeof text);
        fprintf(out, ",\"text\":");
        json_string(out, text);
        if (t->writer != NOBODY) json_place(out, "place", &t->writer_stack, NULL);
        fprintf(out, "}");
      }
    }
    if (has_place(t)) {
      fprintf(out, ",\"stack\":");
      json_stack(out, &t->stack);
    }
    if (s->scripted) json_script(out, &t->script);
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
  json_string(out, s->output);
  fprintf(out, ",\"state\":\"%016llx\"}", (unsigned long long)s->state);
}
