// The command line.
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifndef __wasm__
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#include "archive.h"
#include "explain.h"
#include "search.h"
#include "world.h"

#define VERSION "1.0.0"

enum { EXIT_FOUND = 1, EXIT_USAGE = 2, EXIT_BROKEN = 3 };

static const char USAGE[] =
    "heisenbox finds the thread schedule that makes a program fail, and explains it.\n"
    "\n"
    "  heisenbox test [options] PROGRAM [ARGUMENT...]   look for a schedule that fails\n"
    "  heisenbox replay [options] FILE.world            run a saved failure again\n"
    "  heisenbox run [options] PROGRAM [ARGUMENT...]    run once in the default order\n"
    "\n"
    "PROGRAM is a Linux program for riscv64: a statically linked file of this computer, or a\n"
    "command in a container image. It reads nothing from standard input.\n"
    "\n"
    "What is in the box\n"
    "  --image NAME          file system, environment and user of a container image (needs docker)\n"
    "  --root PATH           file system from a directory or a tar file\n"
    "  --add PATH[:TARGET]   put a file or directory into the box, at /box/NAME or at TARGET\n"
    "  --setup COMMAND       run this shell command once before the tests start\n"
    "  --env NAME=VALUE      set a variable (a Go program of this computer gets GOMAXPROCS=4)\n"
    "  --dir PATH            working directory\n"
    "  --user NAME           user to run as\n"
    "  --memory MB           memory of the box, besides what its files take (512)\n"
    "\n"
    "How to search\n"
    "  --schedules N         give up after N schedules (10000)\n"
    "  --time SECONDS        no further group of runs begins after this time\n"
    "  --timeout SECONDS     a run hangs if it takes so much longer than the first one (60). This is\n"
    "                        time in the box: waiting costs you none. A run that only computes may be\n"
    "                        stopped earlier, unless you give this option.\n"
    "  --pause SECONDS       threads may be stopped for so long, so that timers expire (1)\n"
    "  --seed N              another sequence of random schedules (1)\n"
    "  --workers N           processes to use (one per processor)\n"
    "  --search HOW          guided, or pct or random to compare it with (guided)\n"
    "\n"
    "What comes out\n"
    "  --save FILE           where to keep the failure, replacing that file (PROGRAM.world)\n"
    "  --json                print the result as JSON\n"
    "  --verbose             show what the guest system prints\n"
    "\n"
    "Exit code: 0 no failure found, 1 failure found, 2 wrong usage, 3 heisenbox could not work.\n";

static _Noreturn void fail(int code, const char *format, ...) {
  va_list args;
  va_start(args, format);
  fprintf(stderr, "heisenbox: ");
  vfprintf(stderr, format, args);
  fprintf(stderr, "\n");
  va_end(args);
  exit(code);
}

static double now(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

// ---- options ----

typedef struct {
  const char *image, *root, *setup, *dir, *user, *save;
  const char *add[64], *env[256];
  int add_count, env_count;
  enum strategy strategy;
  uint64_t memory, schedules, seed;
  double time, timeout, pause;
  bool timeout_given;
  bool is_go, lacks_assert;  // of a program that is a file of this computer
  int workers;
  bool json, verbose;
  char **command;
} options_t;

static double number(const char *option, const char *text, double least, double most) {
  char *end;
  double v = strtod(text, &end);
  if (*end || end == text || !(v >= least && v <= most)) fail(EXIT_USAGE, "--%s needs a number from %.15g to %.15g, not '%s'", option, least, most, text);
  return v;
}

static enum strategy strategy_named(const char *name) {
  static const char *const names[] = {[SEARCH_GUIDED] = "guided", [SEARCH_PCT] = "pct", [SEARCH_RANDOM] = "random"};
  for (int i = 0; i < 3; i++)
    if (!strcmp(name, names[i])) return (enum strategy)i;
  fail(EXIT_USAGE, "--search is guided, pct or random, not '%s'", name);
}

static options_t read_options(int argc, char **argv) {
  static const struct option longs[] = {
      {"image", 1, 0, 'i'},     {"root", 1, 0, 'r'},   {"add", 1, 0, 'a'},     {"setup", 1, 0, 's'},
      {"env", 1, 0, 'e'},       {"dir", 1, 0, 'd'},    {"user", 1, 0, 'u'},    {"memory", 1, 0, 'm'},
      {"schedules", 1, 0, 'n'}, {"time", 1, 0, 't'},   {"timeout", 1, 0, 'T'}, {"pause", 1, 0, 'p'}, {"seed", 1, 0, 'S'},
      {"workers", 1, 0, 'w'},   {"save", 1, 0, 'o'},   {"json", 0, 0, 'j'},    {"verbose", 0, 0, 'v'},
      {"search", 1, 0, 'x'},    {"help", 0, 0, 'h'},   {0}};
  options_t o = {.schedules = 10000, .seed = 1, .timeout = 60, .pause = 1, .workers = (int)sysconf(_SC_NPROCESSORS_ONLN)};
  const double many = 1e15, long_time = 1e9;
  int c, at;
  while ((c = getopt_long(argc, argv, "+", longs, &at)) != -1) {
    const char *name = c == '?' ? "" : longs[at].name;
    switch (c) {
      case 'i': o.image = optarg; break;
      case 'r': o.root = optarg; break;
      case 'a':
        if (o.add_count == 64) fail(EXIT_USAGE, "too many --add options");
        o.add[o.add_count++] = optarg;
        break;
      case 's': o.setup = optarg; break;
      case 'e':
        if (!strchr(optarg, '=')) fail(EXIT_USAGE, "--env needs NAME=VALUE, not '%s'", optarg);
        if (o.env_count == 256) fail(EXIT_USAGE, "too many --env options");
        o.env[o.env_count++] = optarg;
        break;
      case 'd':
        if (*optarg != '/') fail(EXIT_USAGE, "--dir is a directory in the box, such as /box, not '%s'", optarg);
        o.dir = optarg;
        break;
      case 'u': o.user = optarg; break;
      case 'm': o.memory = (uint64_t)number(name, optarg, LEAST_MEMORY >> 20, MOST_MEMORY >> 20) << 20; break;
      case 'n': o.schedules = (uint64_t)number(name, optarg, 1, many); break;
      case 't': o.time = number(name, optarg, 0.001, long_time); break;
      case 'T':
        o.timeout = number(name, optarg, 0.001, long_time);
        o.timeout_given = true;
        break;
      case 'p': o.pause = number(name, optarg, 0, long_time); break;
      case 'S': o.seed = (uint64_t)number(name, optarg, 0, many); break;
      case 'w': o.workers = (int)number(name, optarg, 1, MOST_WORKERS); break;
      case 'x': o.strategy = strategy_named(optarg); break;
      case 'o': o.save = optarg; break;
      case 'j': o.json = true; break;
      case 'v': o.verbose = true; break;
      case 'h': printf("%s", USAGE); exit(0);
      default: exit(EXIT_USAGE);
    }
  }
  if (o.workers > MOST_WORKERS) o.workers = MOST_WORKERS;
  if (optind >= argc) fail(EXIT_USAGE, "what shall I run? Try 'heisenbox --help'.");
  o.command = argv + optind;
  return o;
}

// ---- the guest image ----

static uint64_t hash_of(const text_t *t) {
  uint64_t h = 0, w = 0;
  for (size_t i = 0; i < t->len; i += 8) {
    memcpy(&w, t->data + i, t->len - i < 8 ? t->len - i : 8);
    h = mix(h, w);
  }
  return h;
}

static void own_path(char *out, uint32_t size) {
  *out = 0;
#ifdef __APPLE__
  char raw[4096];
  uint32_t room = sizeof raw;
  if (!_NSGetExecutablePath(raw, &room) && strlen(raw) < size) {
    char *real = realpath(raw, NULL);
    snprintf(out, size, "%s", real ? real : raw);
    free(real);
  }
#else
  ssize_t len = readlink("/proc/self/exe", out, size - 1);
  out[len > 0 ? len : 0] = 0;
#endif
}

static text_t load_guest(void) {
  text_t t = {0};
  char self[4096], path[4200];
  const char *given = getenv("HEISENBOX_GUEST");
  if (given) {
    if (!read_whole_file(given, &t)) fail(EXIT_BROKEN, "cannot read %s (from HEISENBOX_GUEST)", given);
    return t;
  }
  own_path(self, sizeof self);
  char *slash = strrchr(self, '/');
  if (slash) *slash = 0;
  static const char *const places[] = {"guest.img", "build/guest.img", "../lib/heisenbox/guest.img"};
  for (size_t i = 0; i < sizeof places / sizeof *places; i++) {
    snprintf(path, sizeof path, "%s/%s", self, places[i]);
    if (read_whole_file(path, &t)) return t;
  }
  fail(EXIT_BROKEN, "guest.img, the Linux system for the box, is not in %s. A release contains it; 'make guest' builds it.", self);
}

// ---- filling the box ----

#define NO_SUCH_TOOL 127

#ifdef __wasm__

static volatile int interrupted;

static void hold_signals(void) {}
static void obey_signals(void) {}

static int run_tool(char *const argv[], text_t *out, bool spared) {
  (void)argv, (void)out, (void)spared;
  return NO_SUCH_TOOL;
}

#else

static volatile sig_atomic_t interrupted, running_tool;
static const int SIGNALS[] = {SIGINT, SIGTERM, SIGHUP};
static struct sigaction before_hold[3];

static void note_signal(int number) {
  interrupted = number;
  if (running_tool) kill(running_tool, number);
}

// While there is something to clean up, a signal only ends the tool that runs.
static void hold_signals(void) {
  struct sigaction note = {.sa_handler = note_signal, .sa_flags = SA_RESTART};
  for (int i = 0; i < 3; i++) {
    sigaction(SIGNALS[i], NULL, &before_hold[i]);
    if (before_hold[i].sa_handler != SIG_IGN) sigaction(SIGNALS[i], &note, NULL);
  }
}

static void obey_signals(void) {
  for (int i = 0; i < 3; i++) sigaction(SIGNALS[i], &before_hold[i], NULL);
  if (interrupted) raise(interrupted);
}

// Returns the exit code of the tool, NO_SUCH_TOOL if there is none, or -1 if a signal ended it.
// A spared tool is not ended by a signal, also not by Ctrl-C, which reaches a whole process group.
static int run_tool(char *const argv[], text_t *out, bool spared) {
  int ends[2];
  if (pipe(ends)) fail(EXIT_BROKEN, "pipe: %s", strerror(errno));
  pid_t pid = fork();
  if (pid < 0) fail(EXIT_BROKEN, "fork: %s", strerror(errno));
  if (!pid) {
    if (spared) setpgid(0, 0);
    dup2(ends[1], 1);
    close(ends[0]), close(ends[1]);
    execvp(argv[0], argv);
    _exit(NO_SUCH_TOOL);
  }
  if (spared) setpgid(pid, pid);  // the child may not have done it yet
  else running_tool = pid;
  if (!spared && interrupted) kill(pid, interrupted);
  close(ends[1]);
  char part[1 << 16];
  for (ssize_t got; (got = read(ends[0], part, sizeof part)) > 0;) text_append(out, part, (size_t)got);
  close(ends[0]);
  int status = 0;
  waitpid(pid, &status, 0);
  running_tool = 0;
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

#endif

// The limits of the agent in the guest, see guest/agent.c.
enum { MOST_SETTINGS = 16384, MOST_SETTING_BYTES = 1 << 22 };

static void check_settings(const text_t *config) {
  uint32_t count = 0;
  for (size_t i = 0; i < config->len; i++) count += !config->data[i];
  if (count >= MOST_SETTINGS || config->len >= MOST_SETTING_BYTES) fail(EXIT_USAGE, "these are too many arguments and variables for a box");
}

static void add_setting(text_t *config, const char *key, const char *value) {
  text_append(config, key, strlen(key));
  text_append(config, "=", 1);
  text_append(config, value, strlen(value) + 1);
}

static void add_image(archive_t *a, text_t *config, options_t *o) {
  text_t id = {0}, tar = {0}, about = {0};
  char *create[] = {"docker", "create", "--platform", "linux/riscv64", (char *)o->image, "true", NULL};
  hold_signals();
  int created = run_tool(create, &id, false);
  if (!id.len) obey_signals();  // there is no container to remove
  if (created == NO_SUCH_TOOL) fail(EXIT_BROKEN, "--image needs docker to read the image, and cannot find it");
  if (!id.len || (created && !interrupted)) fail(EXIT_BROKEN, "docker cannot create a container from the image %s for linux/riscv64", o->image);
  id.data[strcspn(id.data, "\n")] = 0;
  char *export[] = {"docker", "export", id.data, NULL}, *delete[] = {"docker", "rm", id.data, NULL};
  char *inspect[] = {"docker", "inspect", "--format", "{{.Config.WorkingDir}}\n{{.Config.User}}\n{{range .Config.Env}}{{println .}}{{end}}", id.data, NULL};
  int failed = interrupted || run_tool(export, &tar, false);
  failed = failed || interrupted || run_tool(inspect, &about, false);
  text_t ignored = {0};
  run_tool(delete, &ignored, true);
  obey_signals();
  if (failed || !archive_add_tar(a, tar.data, tar.len)) fail(EXIT_BROKEN, "cannot read the image %s", o->image);

  int line_number = 0;
  for (char *line = about.data, *end; line && (end = strchr(line, '\n')); line = end + 1, line_number++) {
    *end = 0;
    if (line_number == 0 && !o->dir && *line) o->dir = strdup(line);
    if (line_number == 1 && !o->user && *line) line[strcspn(line, ":")] = 0, o->user = strdup(line);
    if (line_number >= 2 && *line) add_setting(config, "env", line);
  }
  free(id.data), free(tar.data), free(about.data), free(ignored.data);
}

static void add_root(archive_t *a, const char *path) {
  struct stat st;
  if (stat(path, &st)) fail(EXIT_USAGE, "%s: %s", path, strerror(errno));
  if (S_ISDIR(st.st_mode)) {
    if (!archive_add_host_path(a, path, "")) fail(EXIT_BROKEN, "cannot read all of %s", path);
    return;
  }
  text_t tar = {0};
  if (!read_whole_file(path, &tar) || !archive_add_tar(a, tar.data, tar.len)) fail(EXIT_BROKEN, "%s is not a tar file (it must not be compressed)", path);
  free(tar.data);
}

static const char *base_of(const char *path) {
  const char *slash = strrchr(path, '/');
  return slash ? slash + 1 : path;
}

// Says what is wrong with a program before the guest has to.
static void check_program(const char *path, bool has_system) {
  uint8_t h[64] = {0};
  FILE *f = fopen(path, "rb");
  if (!f) fail(EXIT_USAGE, "%s: %s", path, strerror(errno));
  size_t got = fread(h, 1, sizeof h, f);
  if (got < 64 || memcmp(h, "\177ELF", 4)) {
    fclose(f);
    if (!has_system) fail(EXIT_USAGE, "%s is not a Linux program. For a script, give the box a system with --image.", path);
    return;
  }
  if (h[4] != 2 || h[18] != 243) fail(EXIT_USAGE, "%s is not built for riscv64. See 'Build the program for the box' in the README.", path);
  uint64_t table = 0;
  uint16_t entry, count;
  memcpy(&table, h + 32, 8), memcpy(&entry, h + 54, 2), memcpy(&count, h + 56, 2);
  for (uint16_t i = 0; i < count && !has_system; i++) {
    uint32_t type = 0;
    if (fseek(f, (long)(table + (uint64_t)i * entry), SEEK_SET) || fread(&type, 4, 1, f) != 1) break;
    if (type == 3) fail(EXIT_USAGE, "%s is dynamically linked. Link it with -static, or give the box its libraries with --image or --root.", path);
  }
  fclose(f);
}

// The names that compilers and linkers leave in a program.
static text_t compiler_names(const text_t *elf) {
  text_t names = {0};
  const uint8_t *data = (const uint8_t *)elf->data;
  uint64_t table = 0, strings = 0;
  uint16_t entry = 0, count = 0, strings_index = 0;
  if (elf->len < 64 || memcmp(data, "\177ELF", 4)) return names;
  memcpy(&table, data + 40, 8), memcpy(&entry, data + 58, 2), memcpy(&count, data + 60, 2), memcpy(&strings_index, data + 62, 2);
  if (entry < 64 || table > elf->len || (uint64_t)count * entry > elf->len - table || strings_index >= count) return names;
  memcpy(&strings, data + table + (uint64_t)strings_index * entry + 24, 8);
  for (uint16_t i = 0; i < count; i++) {
    const uint8_t *header = data + table + (uint64_t)i * entry;
    uint32_t name;
    uint64_t at, size;
    memcpy(&name, header, 4), memcpy(&at, header + 24, 8), memcpy(&size, header + 32, 8);
    if (strings > elf->len || name > elf->len - strings || elf->len - strings - name < sizeof ".comment") continue;
    if (memcmp(data + strings + name, ".comment", sizeof ".comment") || at > elf->len || size > elf->len - at) continue;
    text_append(&names, elf->data + at, size);
  }
  return names;
}

// zig's clang gives no vendor or repository after its version, older releases name the one of zig.
static bool built_by_zig(const text_t *elf) {
  text_t names = compiler_names(elf);
  bool zig = false, rust = false;
  for (size_t at = 0; at < names.len; at += strlen(names.data + at) + 1) {
    const char *name = names.data + at;
    zig |= !strncmp(name, "clang version ", 14) && (!strchr(name, '(') || strstr(name, "zig-bootstrap"));
    rust |= !strncmp(name, "rustc ", 6);
  }
  free(names.data);
  return zig && !rust;
}

static bool contains(const text_t *t, const char *part) { return memmem(t->data, t->len, part, strlen(part)) != NULL; }

static void examine_program(options_t *o, const char *path) {
  text_t program = {0};
  if (!read_whole_file(path, &program)) fail(EXIT_BROKEN, "cannot read %s", path);
  o->is_go = contains(&program, "\xff Go buildinf:");
  // musl's words for a failed assert(), and the function that a dynamically linked program asks for
  o->lacks_assert = !o->is_go && built_by_zig(&program) && !contains(&program, "Assertion failed: %s (%s: %s: %d)") && !contains(&program, "__assert_fail");
  free(program.data);
}

static bool sets_variable(const options_t *o, const char *name) {
  for (int i = 0; i < o->env_count; i++)
    if (!strncmp(o->env[i], name, strlen(name)) && o->env[i][strlen(name)] == '=') return true;
  return false;
}

static void add_host_file(archive_t *a, const char *argument) {
  char host[4096], guest[4200];
  const char *colon = strrchr(argument, ':');
  snprintf(host, sizeof host, "%.*s", (int)(colon ? colon - argument : (long)strlen(argument)), argument);
  if (colon) snprintf(guest, sizeof guest, "%s", colon + 1);
  else snprintf(guest, sizeof guest, "/box/%s", base_of(host));
  if (!archive_add_host_path(a, host, guest)) fail(EXIT_USAGE, "cannot read %s", host);
}

static text_t fill_box(options_t *o, char **shown) {
  archive_t a = {0};
  text_t config = {0}, words = {0};
  bool has_system = o->image || o->root;
  if (o->image) add_image(&a, &config, o);
  if (o->root) add_root(&a, o->root);
  file_info_t folder = {.mode = S_IFDIR | 0755}, file = {.mode = S_IFREG | 0644};
  archive_add(&a, ".heisenbox", folder, NULL, 0);
  archive_add(&a, "box", (file_info_t){.mode = S_IFDIR | 0777}, NULL, 0);
  for (int i = 0; i < o->add_count; i++) add_host_file(&a, o->add[i]);

  char program[4200];
  struct stat st;
  snprintf(program, sizeof program, "%s", o->command[0]);
  bool here = !stat(o->command[0], &st);
  if (here && S_ISREG(st.st_mode) && (!has_system || strncmp(o->command[0], "/", 1))) {
    check_program(o->command[0], has_system);
    examine_program(o, o->command[0]);
    snprintf(program, sizeof program, "/box/%s", base_of(o->command[0]));
    if (!archive_add_host_path(&a, o->command[0], program)) fail(EXIT_BROKEN, "cannot read %s", o->command[0]);
    if (!o->dir) o->dir = "/box";
  } else if (!has_system) {
    if (here) fail(EXIT_USAGE, "%s is %s, not a program", o->command[0], S_ISDIR(st.st_mode) ? "a directory" : "not a file");
    fail(EXIT_USAGE, "%s does not exist. For a command of a container image, use --image.", o->command[0]);
  }
  if (!has_system) add_setting(&config, "env", "PATH=/box:/usr/bin:/bin");
  add_setting(&config, "env", "HEISENBOX=1");
  // The box has one processor, so Go would run all goroutines on one thread.
  if (o->is_go && !sets_variable(o, "GOMAXPROCS")) add_setting(&config, "env", "GOMAXPROCS=4");
  for (int i = 0; i < o->env_count; i++) add_setting(&config, "env", o->env[i]);
  add_setting(&config, "dir", o->dir ? o->dir : "/");
  if (o->user) add_setting(&config, "user", o->user);
  if (o->setup) add_setting(&config, "setup", o->setup);
  for (char **arg = o->command; *arg; arg++) {
    bool is_program = arg == o->command;
    const char *word = is_program && !strncmp(program, "/box/", 5) ? base_of(*arg) : *arg;  // whoever gets the .world need not know our folders
    add_setting(&config, "arg", is_program ? program : *arg);
    if (words.len) text_append(&words, " ", 1);
    text_append(&words, word, strlen(word));
  }
  for (size_t i = 0; i < words.len; i++)
    if (words.data[i] == '\n') words.data[i] = ' ';
  *shown = words.data;
  check_settings(&config);
  archive_add(&a, ".heisenbox/config", file, config.data, config.len);
  archive_finish(&a);
  free(config.data);
  return a.bytes;
}

// ---- starting the box ----

static machine_t *start_box(const world_t *w, const text_t *guest, bool verbose) {
  machine_t *m = machine_create(w->memory);
  if (!m) fail(EXIT_BROKEN, "not enough memory for a box of %llu MB", (unsigned long long)(w->memory >> 20));
  if (verbose) m->echo_fd = 2;
  machine_config_t config = {.kernel = guest->data, .kernel_size = guest->len, .initrd = w->initrd.data, .initrd_size = w->initrd.len, .seed = w->seed,
                             .cmdline = verbose ? "earlycon=sbi keep_bootcon rdinit=/.heisenbox/init norandmaps"
                                                : "earlycon=sbi keep_bootcon rdinit=/.heisenbox/init norandmaps loglevel=3"};
  if (!machine_boot(m, &config)) fail(EXIT_BROKEN, "the files do not fit into the box; give it more --memory");
  enum stop_reason reason = machine_run(m, 100000000000ull);
  if (reason != STOP_START) {
    const char *output = m->text[TEXT_OUTPUT].data, *console = m->text[TEXT_CONSOLE].data;
    fprintf(stderr, "%s%s", console && reason != STOP_EXIT ? console : "", output ? output : "");
    fail(EXIT_BROKEN, reason == STOP_EXIT ? "the box could not be prepared" : "the guest system did not start");
  }
  return m;
}

// While the guest unpacks its files they are there twice.
static uint64_t memory_for(const options_t *o, size_t initrd) {
  uint64_t size = (o->memory ? o->memory : 512ull << 20) + 3 * (uint64_t)initrd;
  if (size > MOST_MEMORY) fail(EXIT_USAGE, "the files take more memory than a box can have");
  return (size + (2 << 20) - 1) & ~((2ull << 20) - 1);
}

static int terminal_width(void) {
#ifndef __wasm__
  struct winsize size;
  if (!ioctl(1, TIOCGWINSZ, &size) && size.ws_col) return size.ws_col;
#endif
  return 100;
}

static bool use_color(void) { return isatty(1) && !getenv("NO_COLOR"); }

static void progress(const char *format, ...) {
  if (!isatty(2)) return;
  va_list args;
  va_start(args, format);
  fprintf(stderr, "\r\033[K");
  vfprintf(stderr, format, args);
  va_end(args);
}

static const char *plural(uint64_t n, const char *one, const char *many) { return n == 1 ? one : many; }

static int characters(const char *text, size_t size) {
  int count = 0;
  for (size_t i = 0; i < size; i++) count += (text[i] & 0xc0) != 0x80;
  return count;
}

// Breaks between words, so that no line is wider than the terminal.
static void print_wrapped(int indent, const char *format, ...) {
  char text[1024];
  va_list args;
  va_start(args, format);
  vsnprintf(text, sizeof text, format, args);
  va_end(args);
  int width = terminal_width(), column = 0;
  for (const char *word = text; *word;) {
    size_t size = strcspn(word, " ");
    int length = characters(word, size);
    if (column && column + 1 + length > width) printf("\n"), column = 0;
    printf("%*s%.*s", column ? 1 : indent, "", (int)size, word);
    column += (column ? 1 : indent) + length;
    word += size + strspn(word + size, " ");
  }
  printf("\n");
}

// Runs a saved failure from the very beginning, in a machine of its own.
static story_t *explain_world(const world_t *w, const text_t *guest, const options_t *o) {
  box_t b;
  box_init(&b, start_box(w, guest, o->verbose), o->workers);
  b.instruction_limit = w->instruction_limit;
  b.time_limit = w->time_limit;
  b.points = w->points;
  schedule_use_points(&b.m->schedule, &b.points);
  return explain(&b, &w->departures);
}

// The agent reports this instead of an exit status if it could not start the program.
enum { NOT_STARTED = 0x10000 };

static void check_started(box_t *b, const outcome_t *o) {
  if (o->reason != STOP_EXIT || !(o->exit_code & NOT_STARTED)) return;
  progress("");
  box_run(b, &(plan_t){0});
  fprintf(stderr, "%s", b->m->text[TEXT_OUTPUT].data ? b->m->text[TEXT_OUTPUT].data : "heisenbox: the program could not be started\n");
  exit(EXIT_USAGE);
}

// An instruction takes a nanosecond in the box, so work counts as time.
static void set_timeout(box_t *b, const options_t *o) {
  b->time_limit = (uint64_t)(o->timeout * 1e9);
  b->impatient = o->timeout_given;
  if (b->impatient) b->instruction_limit = b->patience = b->time_limit;
}

// ---- commands ----

static void print_failure(const story_t *story, const char *headline) {
  bool color = use_color();
  printf("%s", color ? "\033[1;31m" : "");
  print_wrapped(0, "%s", headline);
  printf("%s\n", color ? "\033[0m" : "");
  story_print(story, stdout, terminal_width() - 4, color);
}

static void print_found(const failure_t *f, const story_t *story, const char *path, double seconds) {
  char how[80], headline[256];
  uint32_t needed = f->departures.count;
  outcome_text(&f->outcome, how, sizeof how);
  if (!f->number) {
    snprintf(headline, sizeof headline, "Fails in the default order already, without a forced switch: %s.", how);
  } else {
    snprintf(headline, sizeof headline, "Fails: %s. Found with schedule %llu, after %.1f s. %u %s to make it happen every time:", how,
             (unsigned long long)f->number, seconds, needed, plural(needed, "decision is enough", "decisions are needed"));
  }
  print_failure(story, headline);
  if (!f->number && (f->outcome.reason == STOP_LIMIT || f->outcome.reason == STOP_LATE)) printf("\n  If it is only slow, give it more time with --timeout.\n");
  printf("\n  Run it again: heisenbox replay %s", path);
  struct stat saved;
  if (!stat(path, &saved) && saved.st_size >= 1 << 20)
    printf(" (%llu MB, the whole box is in it)", (unsigned long long)(saved.st_size + (1 << 19)) >> 20);
  printf("\n");
}

static void print_statistics(const search_t *s, double total) {
  printf("\"schedules\":%llu,\"different\":%llu,\"points\":%u,\"pairs\":%u,\"unseen_pairs\":%u,\"kept\":%u,\"single_switches\":%llu,\"single_switches_tried\":%llu,"
         "\"instructions_per_run\":%llu,\"seconds\":%.3f",
         (unsigned long long)s->done, (unsigned long long)s->different, s->b->points.count, s->pair_count, s->unseen_count, s->kept_count,
         (unsigned long long)s->singles, (unsigned long long)s->tried.used, (unsigned long long)(s->done ? s->instructions / s->done : 0), total);
}

static int test(options_t *o) {
  world_t w = {.seed = 1};
  text_t guest = load_guest();
  double start = now();
  w.initrd = fill_box(o, &w.command);
  w.guest = hash_of(&guest);
  w.memory = memory_for(o, w.initrd.len);
  progress("starting the box");
  box_t b;
  box_init(&b, start_box(&w, &guest, o->verbose), o->workers);
  set_timeout(&b, o);

  search_t s;
  failure_t failure = {0};
  search_init(&s, &b, o->strategy, (uint64_t)(o->pause * 1e9), o->seed);
  bool found;
  do {
    found = search_step(&s, o->schedules - s.done, &failure);
    progress("%llu %s, %.0f s", (unsigned long long)s.done, plural(s.done, "schedule", "schedules"), now() - start);
  } while (!found && s.done < o->schedules && (!o->time || now() - start < o->time));
  if (!found && s.done == 1 && o->schedules > 1) {
    progress("");
    fail(EXIT_BROKEN, "the time was over after the default order, before any other schedule was tried; give it more with --time");
  }
  double searched = now() - start;
  if (found) check_started(&b, &failure.outcome);

  char path[4096];
  story_t *story = NULL;
  if (found) {
    if (failure.number) {
      progress("schedule %llu fails; looking for the shortest one", (unsigned long long)failure.number);
      shrink(&s, &failure);
    }
    progress("explaining the failure");
    w.points = b.points;
    w.departures = failure.departures;
    w.instruction_limit = b.instruction_limit;
    w.time_limit = b.time_limit;
    story = explain_world(&w, &guest, o);
    if (!outcome_same(&story->outcome, &failure.outcome)) fail(EXIT_BROKEN, "the failure did not repeat; this is a bug in heisenbox");
    snprintf(path, sizeof path, "%s%s", o->save ? o->save : base_of(o->command[0]), o->save ? "" : ".world");
    if (!world_save(&w, path)) fail(EXIT_BROKEN, "cannot write %s: %s", path, strerror(errno));
  }
  progress("");

  if (o->json) {
    printf("{\"found\":%s,\"command\":", found ? "true" : "false");
    json_string(stdout, w.command);
    printf(",");
    print_statistics(&s, now() - start);
    if (found) {
      printf(",\"schedule\":%llu,\"seconds_to_failure\":%.3f,\"switches\":%u,\"world\":", (unsigned long long)failure.number, searched, failure.departures.count);
      json_string(stdout, path);
      printf(",\"failure\":");
      story_print_json(story, stdout);
    }
    printf("}\n");
  } else if (found) {
    print_found(&failure, story, path, searched);
  } else {
    printf("No failure in %llu %s (%llu of them different), %.1f s.\n", (unsigned long long)s.done, plural(s.done, "schedule", "schedules"),
           (unsigned long long)s.different, now() - start);
    printf("  %u %s where threads may meet; %llu of %llu possible single %s there %s tried.\n", b.points.count,
           plural(b.points.count, "place", "places"), (unsigned long long)s.tried.used, (unsigned long long)s.singles,
           plural(s.singles, "switch", "switches"), plural(s.singles, "was", "were"));
    if (!s.choices && s.different == 1)
      print_wrapped(2, "The program never had two threads that could run at the same time, so there was nothing to rearrange.");
    if (o->lacks_assert) print_wrapped(2, "The program contains no assert(): zig removes them from -O1 on. Compile with -UNDEBUG to keep them.");
  }
  if (story) story_free(story);
  return found ? EXIT_FOUND : 0;
}

static int replay(options_t *o) {
  world_t w;
  text_t guest = load_guest();
  const char *problem = world_load(&w, o->command[0]);
  if (problem) fail(EXIT_USAGE, "%s: %s", o->command[0], problem);
  if (w.guest != hash_of(&guest)) fail(EXIT_BROKEN, "%s was saved with another guest.img", o->command[0]);
  progress("running the failure again under observation");
  story_t *story = explain_world(&w, &guest, o);
  progress("");
  bool fails = outcome_fails(&story->outcome);
  if (o->json) {
    printf("{\"command\":");
    json_string(stdout, w.command);
    printf(",\"failure\":");
    story_print_json(story, stdout);
    printf("}\n");
  } else {
    char how[80], headline[256];
    snprintf(headline, sizeof headline, "%s: %s.", w.command, outcome_text(&story->outcome, how, sizeof how));
    print_failure(story, headline);
  }
  story_free(story);
  return fails ? EXIT_FOUND : 0;
}

static int run(options_t *o) {
  world_t w = {.seed = 1};
  text_t guest = load_guest();
  w.initrd = fill_box(o, &w.command);
  w.memory = memory_for(o, w.initrd.len);
  machine_t *m = start_box(&w, &guest, o->verbose);
  box_t b;
  box_init(&b, m, 1);
  set_timeout(&b, o);
  double before = now();
  outcome_t outcome = box_run(&b, &(plan_t){0});
  double took = now() - before;
  check_started(&b, &outcome);
  char how[80];
  if (m->text[TEXT_OUTPUT].len) fwrite(m->text[TEXT_OUTPUT].data, 1, m->text[TEXT_OUTPUT].len, stdout);
  fflush(stdout);
  fprintf(stderr, "heisenbox: %s, %.1f million instructions in %.2f s\n", outcome_text(&outcome, how, sizeof how), (double)outcome.instructions / 1e6, took);
  if (outcome.reason != STOP_EXIT) return EXIT_BROKEN;
  int signal = (int)(outcome.exit_code & 0x7f);
  return signal ? 128 + signal : (int)(outcome.exit_code >> 8 & 0xff);
}

static _Noreturn void no_command(const char *word) {
  struct stat st;
  if (stat(word, &st) || !S_ISREG(st.st_mode)) fail(EXIT_USAGE, "there is no command '%s'. Try 'heisenbox --help'.", word);
  const char *dot = strrchr(word, '.');
  fail(EXIT_USAGE, "there is no command '%s'. Try 'heisenbox %s %s'.", word, dot && !strcmp(dot, ".world") ? "replay" : "test", word);
}

int main(int argc, char **argv) {
  if (argc < 2 || !strcmp(argv[1], "--help") || !strcmp(argv[1], "-h") || !strcmp(argv[1], "help")) {
    printf("%s", USAGE);
    return argc < 2 ? EXIT_USAGE : 0;
  }
  if (!strcmp(argv[1], "--version")) {
    printf("heisenbox " VERSION "\n");
    return 0;
  }
  static char name[] = "heisenbox";
  const char *command = argv[1];
  int (*action)(options_t *) = !strcmp(command, "test") ? test : !strcmp(command, "replay") ? replay : !strcmp(command, "run") ? run : NULL;
  if (!action) no_command(command);
  argv[1] = name;  // getopt puts it into its messages
  options_t o = read_options(argc - 1, argv + 1);
  return action(&o);
}
