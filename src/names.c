#include "names.h"

#include <stdio.h>

// Lets the agent of the guest send a file, starting from the snapshot.
static void fetch_file(box_t *b, const char *path, text_t *out) {
  machine_t *m = b->m;
  machine_restore(m, b->start);
  schedule_follow(&m->schedule, &(plan_t){0});
  m->cpu.x[11] = 1;  // the answer to its question what to do
  m->input = path;
  m->input_len = strlen(path);
  m->deadline = NEVER;
  if (machine_run(m, m->cpu.icount + b->instruction_limit) == STOP_EXIT && m->exit_code == 0)
    text_append(out, m->text[TEXT_FILE].data, m->text[TEXT_FILE].len);
  m->input = NULL;
  m->input_len = 0;
}

void files_read(files_t *f, box_t *b) {
  machine_t *m = b->m;
  uint32_t known = f->count, mapping_count = m->mapping_count;  // another run starts below
  f->count = m->path_count;
  f->list = realloc(f->list, f->count * sizeof *f->list + 1);
  if (!f->list) abort();
  for (uint32_t i = known; i < f->count; i++) f->list[i] = (file_t){.path = m->paths[i]};
  for (uint32_t i = 0; i < f->count; i++) {
    file_t *file = &f->list[i];
    bool used = false;
    for (uint32_t k = 0; k < mapping_count; k++) used |= m->mappings[k].path == i && m->mappings[k].code;
    if (!used || file->read) continue;
    file->read = true;
    fetch_file(b, file->path, &file->bytes);
    file->symbols = symbols_open(file->bytes.data, file->bytes.len);
  }
}

void files_free(files_t *f) {
  for (uint32_t i = 0; i < f->count; i++) {
    if (f->list[i].symbols) symbols_close(f->list[i].symbols);
    free(f->list[i].bytes.data);
  }
  free(f->list);
}

names_t names_of(const machine_t *m, const files_t *files) {
  names_t n = {.files = files, .mapping_count = m->mapping_count, .thread_count = m->schedule.thread_count, .older = m->schedule.older};
  n.mappings = malloc(n.mapping_count * sizeof *n.mappings + 1);
  n.threads = malloc(n.thread_count * sizeof *n.threads + 1);
  if (!n.mappings || !n.threads) abort();
  memcpy(n.mappings, m->mappings, n.mapping_count * sizeof *n.mappings);
  memcpy(n.threads, m->schedule.threads, n.thread_count * sizeof *n.threads);
  return n;
}

void names_free(names_t *n) { free(n->mappings), free(n->threads); }

char *copy_text(const char *text) {
  char *s = text ? strdup(text) : NULL;
  if (text && !s) abort();
  return s;
}

void free_frame(frame_t *f) { free(f->function), free(f->file), free(f->object); }

void free_trace(trace_t *t) {
  for (uint32_t i = 0; i < t->count; i++) free_frame(&t->frame[i]);
}

// A process that never called exec runs what its parent ran.
static const mapping_t *find_mapping(const names_t *n, uint32_t thread, uint64_t pc) {
  for (uint32_t at = thread; at != NOBODY; at = n->threads[at].parent) {
    for (uint32_t i = n->mapping_count; i-- > 0;) {
      const mapping_t *a = &n->mappings[i];
      if (a->process != n->threads[at].process) continue;
      if (a->path == NO_PATH) return NULL;
      if (a->code && pc >= a->start && pc < a->end) return a;
    }
  }
  return NULL;
}

// Libraries can have debug information, too. Theirs has paths of the computer where they were
// built, or of the place where a compiler keeps its libraries.
static bool library_source(const char *file) {
  static const char *const beginnings[] = {"library/std/", "library/core/", "library/alloc/", "c/malloc.zig"};
  static const char *const folders[] = {
      "/libc/musl/", "/lib/std/", "/lib/c/", "/compiler_rt", "/libcxx", "/libunwind/",       // zig cc
      "/include/c++/", "/usr/include/", "/usr/lib/", "/usr/src/", "/nptl/", "/sysdeps/",
      "/rustc/", "/rustlib/", "/.cargo/registry/",
      "/usr/local/go/", "/libexec/src/", "/go/pkg/mod/"};
  if (!file) return false;
  for (size_t i = 0; i < sizeof beginnings / sizeof *beginnings; i++)
    if (!strncmp(file, beginnings[i], strlen(beginnings[i]))) return true;
  for (size_t i = 0; i < sizeof folders / sizeof *folders; i++)
    if (strstr(file, folders[i])) return true;
  return false;
}

// The functions at an address, the innermost inlined one first. There is always at least one.
static uint32_t name_functions(const names_t *n, uint32_t thread, uint64_t pc, frame_t *out, uint32_t most) {
  const mapping_t *a = find_mapping(n, thread, pc);
  if (!a || a->path >= n->files->count) {
    *out = (frame_t){.offset = pc};
    return 1;
  }
  const file_t *file = &n->files->list[a->path];
  uint64_t offset = pc - a->start + a->offset, address;
  place_t place[MAX_FRAMES] = {0};
  uint32_t count = 0;
  if (file->symbols && symbols_address(file->symbols, offset, &address)) count = symbols_frames(file->symbols, address, place, most);
  if (!count) count = 1;
  for (uint32_t i = 0; i < count; i++)
    out[i] = (frame_t){.function = copy_text(place[i].function), .file = copy_text(place[i].file), .line = place[i].line,
                       .object = copy_text(file->path), .offset = offset, .library = library_source(place[i].file)};
  return count;
}

frame_t name_code(const names_t *n, uint32_t thread, uint64_t pc) {
  frame_t f;
  name_functions(n, thread, pc, &f, 1);
  return f;
}

bool own_code(const names_t *n, uint32_t thread, uint64_t pc) {
  frame_t f = name_code(n, thread, pc);
  bool own = f.file && !f.library;
  free_frame(&f);
  return own;
}

// The user's own code if there is any, or else the best that is known.
static uint32_t find_own(const trace_t *s) {
  uint32_t with_file = s->count, with_name = s->count;
  for (uint32_t i = s->count; i-- > 0;) {
    if (s->frame[i].file) with_file = i;
    if (s->frame[i].function) with_name = i;
  }
  for (uint32_t i = 0; i < s->count; i++)
    if (s->frame[i].file && !s->frame[i].library) return i;
  return with_file < s->count ? with_file : with_name < s->count ? with_name : s->count - 1;
}

trace_t name_stack(const names_t *n, uint32_t thread, uint64_t pc, const uint64_t *back, uint32_t depth) {
  trace_t s = {0};
  s.count = name_functions(n, thread, pc, s.frame, MAX_FRAMES);
  // A return address points behind the call. One byte before it is still the call.
  for (uint32_t i = 0; i < depth && s.count < MAX_FRAMES; i++)
    s.count += name_functions(n, thread, back[i] - 1, &s.frame[s.count], MAX_FRAMES - s.count);
  s.own = find_own(&s);
  return s;
}

bool name_variable(const names_t *n, uint32_t thread, uint64_t va, char *out, size_t size) {
  // Data has the same distance to code in memory as in the file, so code tells where it is.
  for (uint32_t at = thread; at != NOBODY; at = n->threads[at].parent) {
    for (uint32_t i = n->mapping_count; i-- > 0;) {
      const mapping_t *a = &n->mappings[i];
      if (a->process != n->threads[at].process || !a->code || a->path >= n->files->count) continue;
      const symbols_t *symbols = n->files->list[a->path].symbols;
      const char *name;
      uint64_t address, offset, length;
      if (!symbols || !symbols_address(symbols, a->offset, &address)) continue;
      if (!symbols_object(symbols, va - a->start + address, &name, &offset, &length)) continue;
      if (offset) snprintf(out, size, "%s+%llu", name, (unsigned long long)offset);
      else snprintf(out, size, "%s", name);
      return true;
    }
  }
  return false;
}
