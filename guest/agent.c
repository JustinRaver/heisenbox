// The first process of the guest. It prepares the system, runs the setup command, tells the
// machine that the test may begin, runs the test and reports how it ended.
//
// It is linked with nolibc, the tiny C library that lives in the Linux tree.
#include "nolibc.h"

enum { STREAM = 0x4801, START = 0x4802, EXIT = 0x4803 };
enum { RUN_TEST = 0, SEND_FILE = 1 };
enum { NOT_STARTED = 0x10000 };

#define MOST 16384  // check_settings() in src/main.c knows these limits
static char config[1 << 22], *arg[MOST + 1], *env[MOST + 1], *dir = "/", *setup, *user;
static int args, envs, box, *not_started;  // the last one lies in memory that children share

static void wait_forever(void) {
  for (;;) syscall(__NR_ppoll, 0, 0, 0, 0, 0);
}

static void complain(const char *what) {
  write(2, "heisenbox: ", 11);
  write(2, what, strlen(what));
  write(2, "\n", 1);
}

static void give_up(void) {
  ioctl(box, EXIT, NOT_STARTED);
  wait_forever();
}

static void child_fails(const char *what) {
  complain(what);
  *not_started = 1;
  exit(1);
}

static void make_mount(const char *type, const char *to, const char *options) {
  mkdir(to, 0755);
  mount(type, to, type, 0, options);
}

static void prepare_system(void) {
  make_mount("devtmpfs", "/dev", NULL);
  make_mount("proc", "/proc", NULL);
  make_mount("sysfs", "/sys", NULL);
  make_mount("devpts", "/dev/pts", NULL);
  make_mount("tmpfs", "/dev/shm", "mode=1777");
  make_mount("tmpfs", "/run", "mode=0755");
  mkdir("/tmp", 01777);
  chmod("/tmp", 01777);
  symlink("/proc/self/fd", "/dev/fd");
  symlink("/proc/self/fd/0", "/dev/stdin");
  symlink("/proc/self/fd/1", "/dev/stdout");
  symlink("/proc/self/fd/2", "/dev/stderr");

  // A fixed day, so that certificates are valid and every run sees the same one.
  long long day[2] = {1767225600, 0};
  syscall(__NR_clock_settime, 0, day);
  syscall(__NR_sethostname, "heisenbox", 9);

  // Any socket will do. One for the network would tell the machine to expect surprises, see src/syscalls.c.
  struct { char name[16]; short flags; char rest[22]; } loopback = {"lo", 1, {0}};
  int s = (int)syscall(__NR_socket, 1 /* AF_UNIX */, 1, 0);
  ioctl(s, 0x8914, &loopback);
  close(s);
}

static void open_streams(void) {
  int null = open("/dev/null", O_RDWR);
  box = open("/dev/heisenbox", O_RDWR);
  int out = open("/dev/heisenbox", O_RDWR), err = open("/dev/heisenbox", O_RDWR);
  ioctl(out, STREAM, 1);
  ioctl(err, STREAM, 2);
  box = (int)syscall(__NR_fcntl, box, 1030 /* F_DUPFD_CLOEXEC */, 10);
  dup2(null, 0);
  dup2(out, 1);
  dup2(err, 2);
  for (int i = 3; i < 10; i++) close(i);
}

// The configuration is a list of "key=value", each ended by a zero byte.
static void read_config(void) {
  int f = open("/.heisenbox/config", O_RDONLY), len = 0, got;
  while ((got = read(f, config + len, sizeof config - 1 - len)) > 0) len += got;
  close(f);
  for (char *p = config; p < config + len; p += strlen(p) + 1) {
    char *value = strchr(p, '=');
    if (!value) continue;
    *value++ = 0;
    if (!strcmp(p, "arg") && args < MOST) arg[args++] = value;
    if (!strcmp(p, "env") && envs < MOST) env[envs++] = value;
    if (!strcmp(p, "dir")) dir = value;
    if (!strcmp(p, "setup")) setup = value;
    if (!strcmp(p, "user")) user = value;
    p = value;
  }
}

static char *next_field(char **line) {
  char *start = *line, *end = strchr(start, ':');
  if (end) *end++ = 0;
  *line = end ? end : start + strlen(start);
  return start;
}

static void become_user(void) {
  static char passwd[1 << 16];
  if (!user) return;
  int uid = atoi(user), gid = uid, found = user[0] >= '0' && user[0] <= '9';
  int f = open("/etc/passwd", O_RDONLY), len = f < 0 ? 0 : read(f, passwd, sizeof passwd - 1);
  close(f);
  for (char *line = passwd; len > 0 && *line;) {
    char *end = strchr(line, '\n'), *rest = line;
    if (end) *end = 0;
    char *name = next_field(&rest);
    next_field(&rest);
    int its_uid = atoi(next_field(&rest)), its_gid = atoi(next_field(&rest));
    if (!strcmp(name, user) || (found && its_uid == uid)) uid = its_uid, gid = its_gid, found = 1;
    if (!end) break;
    line = end + 1;
  }
  if (!found) child_fails("this user does not exist in the image");
  syscall(__NR_setgroups, 1, &gid);
  if (syscall(__NR_setgid, gid) || syscall(__NR_setuid, uid)) child_fails("cannot change to this user");
}

static int run(char **command) {
  int pid = fork(), status = 0, got;
  if (pid == 0) {
    setsid();
    become_user();
    if (chdir(dir)) child_fails("the working directory does not exist");
    char *path = "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";
    for (int i = 0; i < envs; i++)
      if (!strncmp(env[i], "PATH=", 5)) path = env[i] + 5;
    if (strchr(command[0], '/')) execve(command[0], command, env);
    while (*path && !strchr(command[0], '/')) {
      static char full[4096];
      char *end = strchr(path, ':');
      size_t len = end ? (size_t)(end - path) : strlen(path), name = strlen(command[0]);
      if (len + name + 2 < sizeof full) {
        memcpy(full, path, len);
        full[len] = '/';
        memcpy(full + len + 1, command[0], name + 1);
        execve(full, command, env);
      }
      path += len + (end != NULL);
    }
    child_fails(errno == ENOENT  ? "the program, or the loader or shell it needs, does not exist in the box"
                : errno == E2BIG ? "Linux does not take so many arguments and variables"
                                 : "the program cannot be executed; is it built for riscv64?");
  }
  while ((got = waitpid(-1, &status, 0)) != pid && got >= 0) {}
  if (*not_started || got < 0) give_up();
  return status;
}

static void send_file(void) {
  static char path[4096], data[1 << 16];
  int len = read(box, path, sizeof path - 1), out = open("/dev/heisenbox", O_RDWR), got;
  path[len > 0 ? len : 0] = 0;
  ioctl(out, STREAM, 3);
  int f = open(path, O_RDONLY);
  while (f >= 0 && (got = read(f, data, sizeof data)) > 0)
    for (int at = 0, n; at < got; at += n)
      if ((n = write(out, data + at, got - at)) <= 0) break;
  ioctl(box, EXIT, f < 0);
}

int main(void) {
  prepare_system();
  open_streams();
  read_config();
  not_started = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  if (setup) {
    char *shell[] = {"/bin/sh", "-ec", setup, NULL};
    if (run(shell)) {
      complain("the setup command failed");
      give_up();
    }
  }
  if (ioctl(box, START, 0) == SEND_FILE) send_file();
  else ioctl(box, EXIT, run(arg));
  wait_forever();
}
