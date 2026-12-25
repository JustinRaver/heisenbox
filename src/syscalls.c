#include "syscalls.h"

#include <stddef.h>

#define PATH(name, at) {name, at, -1, 0}
#define FD(name) {name, -1, 0, 0}
#define PLAIN(name) {name, -1, -1, 0}
#define BORING(name) {name, -1, -1, 1}

static const syscall_t calls[] = {
    [17] = PLAIN("getcwd"), [19] = PLAIN("eventfd2"), [20] = PLAIN("epoll_create1"), [21] = FD("epoll_ctl"),
    [22] = FD("epoll_pwait"), [23] = FD("dup"), [24] = FD("dup3"), [25] = FD("fcntl"), [26] = PLAIN("inotify_init1"),
    [27] = FD("inotify_add_watch"), [29] = FD("ioctl"), [32] = FD("flock"), [33] = PATH("mknodat", 1),
    [34] = PATH("mkdirat", 1), [35] = PATH("unlinkat", 1), [36] = PATH("symlinkat", 2), [37] = PATH("linkat", 3),
    [38] = PATH("renameat", 3), [40] = PATH("mount", 1), [43] = PATH("statfs", 0), [45] = PATH("truncate", 0),
    [46] = FD("ftruncate"), [47] = FD("fallocate"), [48] = PATH("faccessat", 1), [49] = PATH("chdir", 0),
    [52] = FD("fchmod"), [53] = PATH("fchmodat", 1), [54] = PATH("fchownat", 1), [55] = FD("fchown"),
    [56] = PATH("openat", 1), [57] = FD("close"), [59] = PLAIN("pipe2"), [61] = FD("getdents64"), [62] = FD("lseek"),
    [63] = FD("read"), [64] = FD("write"), [65] = FD("readv"), [66] = FD("writev"), [67] = FD("pread64"),
    [68] = FD("pwrite64"), [69] = FD("preadv"), [70] = FD("pwritev"), [71] = FD("sendfile"), [72] = PLAIN("pselect6"),
    [73] = PLAIN("ppoll"), [74] = PLAIN("signalfd4"), [76] = FD("splice"), [78] = PATH("readlinkat", 1),
    [79] = PATH("newfstatat", 1), [80] = FD("fstat"), [81] = PLAIN("sync"), [82] = FD("fsync"),
    [83] = FD("fdatasync"), [85] = PLAIN("timerfd_create"), [86] = FD("timerfd_settime"),
    [87] = FD("timerfd_gettime"), [88] = PATH("utimensat", 1), [93] = BORING("exit"), [94] = PLAIN("exit_group"),
    [95] = PLAIN("waitid"), [96] = BORING("set_tid_address"), [98] = BORING("futex"),
    [99] = BORING("set_robust_list"), [100] = BORING("get_robust_list"), [101] = PLAIN("nanosleep"),
    [103] = PLAIN("setitimer"), [107] = PLAIN("timer_create"), [110] = PLAIN("timer_settime"),
    [111] = PLAIN("timer_delete"), [113] = BORING("clock_gettime"), [114] = BORING("clock_getres"),
    [115] = PLAIN("clock_nanosleep"), [120] = BORING("sched_getscheduler"), [121] = BORING("sched_getparam"),
    [122] = BORING("sched_setaffinity"), [123] = BORING("sched_getaffinity"), [124] = BORING("sched_yield"),
    [129] = PLAIN("kill"), [130] = PLAIN("tkill"), [131] = PLAIN("tgkill"), [132] = BORING("sigaltstack"),
    [133] = PLAIN("rt_sigsuspend"), [134] = BORING("rt_sigaction"), [135] = BORING("rt_sigprocmask"),
    [136] = PLAIN("rt_sigpending"), [137] = PLAIN("rt_sigtimedwait"), [138] = PLAIN("rt_sigqueueinfo"),
    [139] = BORING("rt_sigreturn"), [141] = BORING("getpriority"), [153] = BORING("times"), [154] = PLAIN("setpgid"),
    [155] = BORING("getpgid"), [156] = BORING("getsid"), [157] = PLAIN("setsid"), [160] = BORING("uname"),
    [163] = BORING("getrlimit"), [164] = BORING("setrlimit"), [165] = BORING("getrusage"), [166] = PLAIN("umask"),
    [167] = BORING("prctl"), [168] = BORING("getcpu"), [169] = BORING("gettimeofday"), [172] = BORING("getpid"),
    [173] = BORING("getppid"), [174] = BORING("getuid"), [175] = BORING("geteuid"), [176] = BORING("getgid"),
    [177] = BORING("getegid"), [178] = BORING("gettid"), [179] = BORING("sysinfo"), [186] = PLAIN("msgget"),
    [188] = PLAIN("msgrcv"), [189] = PLAIN("msgsnd"), [190] = PLAIN("semget"), [191] = PLAIN("semctl"),
    [192] = PLAIN("semtimedop"), [193] = PLAIN("semop"), [194] = PLAIN("shmget"), [195] = PLAIN("shmctl"),
    [196] = PLAIN("shmat"), [197] = PLAIN("shmdt"), [198] = PLAIN("socket"), [199] = PLAIN("socketpair"),
    [200] = FD("bind"), [201] = FD("listen"), [202] = FD("accept"), [203] = FD("connect"), [204] = FD("getsockname"),
    [205] = FD("getpeername"), [206] = FD("sendto"), [207] = FD("recvfrom"), [208] = FD("setsockopt"),
    [209] = FD("getsockopt"), [210] = FD("shutdown"), [211] = FD("sendmsg"), [212] = FD("recvmsg"),
    [214] = BORING("brk"), [215] = BORING("munmap"), [216] = BORING("mremap"), [220] = PLAIN("clone"),
    [221] = PATH("execve", 0), [222] = BORING("mmap"), [226] = BORING("mprotect"), [227] = PLAIN("msync"),
    [228] = BORING("mlock"), [232] = BORING("mincore"), [233] = BORING("madvise"), [242] = FD("accept4"),
    [243] = FD("recvmmsg"), [258] = BORING("riscv_hwprobe"), [259] = BORING("riscv_flush_icache"),
    [260] = PLAIN("wait4"), [261] = BORING("prlimit64"), [269] = FD("sendmmsg"), [270] = PLAIN("process_vm_readv"),
    [271] = PLAIN("process_vm_writev"), [276] = PATH("renameat2", 3), [278] = PLAIN("getrandom"),
    [279] = PLAIN("memfd_create"), [281] = PATH("execveat", 1), [283] = PLAIN("membarrier"),
    [285] = FD("copy_file_range"), [291] = PATH("statx", 1), [293] = BORING("rseq"),
    [424] = PLAIN("pidfd_send_signal"), [425] = PLAIN("io_uring_setup"), [426] = FD("io_uring_enter"),
    [434] = PLAIN("pidfd_open"), [435] = PLAIN("clone3"), [436] = PLAIN("close_range"), [437] = PATH("openat2", 1),
    [439] = PATH("faccessat2", 1), [441] = FD("epoll_pwait2"), [449] = BORING("futex_waitv"),
};

syscall_t syscall_info(uint64_t number) {
  if (number < sizeof calls / sizeof *calls && calls[number].name) return calls[number];
  return (syscall_t){NULL, -1, -1, 0};
}

bool syscall_moves_data(uint64_t number) {
  syscall_t info = syscall_info(number);
  bool begins_or_ends = number == CLONE || number == CLONE3 || number == EXECVE || number == EXECVEAT || number == EXIT_GROUP;
  return info.name && !info.boring && !begins_or_ends;
}

static bool range(uint64_t start, uint64_t size, uint64_t *from, uint64_t *to) {
  const uint64_t end_of_user_memory = 1ull << 38;
  *from = start;
  *to = start + size;
  return size && start < end_of_user_memory && size <= end_of_user_memory - start;
}

bool syscall_takes_memory(uint64_t number, const uint64_t *arg, uint64_t *from, uint64_t *to) {
  enum { READ_AND_WRITE = 3, MAP_FIXED = 16, DONT_NEED = 4, FREE = 8, REMOVE = 9, DONT_NEED_LOCKED = 24 };
  bool takes = number == MUNMAP || number == MREMAP || (number == MMAP && arg[3] & MAP_FIXED) ||
               (number == MPROTECT && (arg[2] & READ_AND_WRITE) != READ_AND_WRITE) ||
               (number == MADVISE && (arg[2] == DONT_NEED || arg[2] == FREE || arg[2] == REMOVE || arg[2] == DONT_NEED_LOCKED));
  return takes && range(arg[0], arg[1], from, to);
}

bool syscall_replaces_memory(uint64_t number, const uint64_t *arg, uint64_t result, uint64_t *from, uint64_t *to) {
  if (error_name(result)) return false;
  return (number == MMAP && range(result, arg[1], from, to)) || (number == MREMAP && result != arg[0] && range(result, arg[2], from, to));
}

bool syscall_brings_surprises(uint64_t number, const uint64_t *arg) {
  enum { FCNTL = 25, TIMERFD_SETTIME = 86, SETITIMER = 103, TIMER_SETTIME = 110, CLOCK_SETTIME = 112, CLOCK_NANOSLEEP = 115,
         SETRLIMIT = 164, SETTIMEOFDAY = 170, ADJTIMEX = 171, SOCKET = 198, PRLIMIT = 261, CLOCK_ADJTIME = 266, SCHED_SETATTR = 274,
         IO_URING_SETUP = 425 };
  enum { SET_LEASE = 1024, REALTIME = 0, MONOTONIC = 1, BOOT_TIME = 7, LIMIT_OF_CPU = 0, UNIX = 1 };
  switch (number) {
    case TIMERFD_SETTIME: case SETITIMER: case TIMER_SETTIME: case CLOCK_SETTIME: case SETTIMEOFDAY: case ADJTIMEX: case CLOCK_ADJTIME:
    case SCHED_SETATTR: case IO_URING_SETUP: return true;
    case CLOCK_NANOSLEEP: return arg[0] != REALTIME && arg[0] != MONOTONIC && arg[0] != BOOT_TIME;  // but the processor time of somebody
    case SETRLIMIT: return arg[0] == LIMIT_OF_CPU;
    case PRLIMIT: return arg[1] == LIMIT_OF_CPU && arg[2];
    case FCNTL: return arg[1] == SET_LEASE;
    case SOCKET: return arg[0] != UNIX;
    default: return false;
  }
}

bool syscall_changes_nothing(uint64_t number, uint64_t result) {
  enum { EPOLL_PWAIT = 22, PSELECT = 72, PPOLL = 73, FUTEX = 98, SCHED_GETSCHEDULER = 120, SCHED_GETAFFINITY = 123, SCHED_YIELD = 124,
         GETCPU = 168, GETPID = 172, GETTID = 178, MEMBARRIER = 283, EPOLL_PWAIT2 = 441 };
  enum { INTERRUPTED = 4, IN_PROGRESS = 115, MOST_ERRORS = 511 };
  uint64_t error = -result;
  if (error && error <= MOST_ERRORS) return error != INTERRUPTED && error != IN_PROGRESS;
  switch (number) {
    case FUTEX: case SCHED_GETSCHEDULER: case SCHED_GETAFFINITY: case SCHED_YIELD: case GETCPU: case MEMBARRIER: return true;
    case EPOLL_PWAIT: case PSELECT: case PPOLL: case EPOLL_PWAIT2: return result == 0;  // else an event may have been taken away
    default: return number >= GETPID && number <= GETTID;
  }
}

static const char *const errors[] = {
    [1] = "EPERM", [2] = "ENOENT", [3] = "ESRCH", [4] = "EINTR", [5] = "EIO", [6] = "ENXIO", [7] = "E2BIG", [8] = "ENOEXEC",
    [9] = "EBADF", [10] = "ECHILD", [11] = "EAGAIN", [12] = "ENOMEM", [13] = "EACCES", [14] = "EFAULT", [16] = "EBUSY",
    [17] = "EEXIST", [18] = "EXDEV", [19] = "ENODEV", [20] = "ENOTDIR", [21] = "EISDIR", [22] = "EINVAL", [23] = "ENFILE",
    [24] = "EMFILE", [25] = "ENOTTY", [26] = "ETXTBSY", [27] = "EFBIG", [28] = "ENOSPC", [29] = "ESPIPE", [30] = "EROFS",
    [31] = "EMLINK", [32] = "EPIPE", [34] = "ERANGE", [35] = "EDEADLK", [36] = "ENAMETOOLONG", [37] = "ENOLCK",
    [38] = "ENOSYS", [39] = "ENOTEMPTY", [40] = "ELOOP", [42] = "ENOMSG", [43] = "EIDRM", [61] = "ENODATA", [62] = "ETIME",
    [71] = "EPROTO", [75] = "EOVERFLOW", [88] = "ENOTSOCK", [90] = "EMSGSIZE", [92] = "ENOPROTOOPT", [95] = "EOPNOTSUPP",
    [97] = "EAFNOSUPPORT", [98] = "EADDRINUSE", [99] = "EADDRNOTAVAIL", [100] = "ENETDOWN", [101] = "ENETUNREACH",
    [103] = "ECONNABORTED", [104] = "ECONNRESET", [105] = "ENOBUFS", [106] = "EISCONN", [107] = "ENOTCONN",
    [110] = "ETIMEDOUT", [111] = "ECONNREFUSED", [113] = "EHOSTUNREACH", [114] = "EALREADY", [115] = "EINPROGRESS",
    [116] = "ESTALE", [122] = "EDQUOT", [125] = "ECANCELED", [130] = "EOWNERDEAD", [131] = "ENOTRECOVERABLE",
};

const char *error_name(uint64_t result) {
  uint64_t number = -result;
  return number < sizeof errors / sizeof *errors ? errors[number] : NULL;
}
