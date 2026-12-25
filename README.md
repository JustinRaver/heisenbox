# heisenbox

Finds the order of threads that makes a program fail, repeats it every time, and shows why.

Some tests fail once in ten thousand runs, and never while you are looking. heisenbox runs such a program on a small
computer made of software. A real Linux boots on it, but nothing is left to chance: heisenbox decides which thread
runs, and can change that before any single instruction. It searches for an order that makes the program fail, takes
away every switch that is not needed for it, and prints what is left:

```
$ heisenbox test ./cache
Fails: killed by SIGABRT. Found with schedule 225, after 0.2 s. 1 decision is enough to make it happen every time:

  thread 2 (look_up)                              thread 3 (replace)
  reads cached = &block A
      cache.c:37 look_up
  || is stopped before
      cache.c:39 look_up
                                                  reads cached = &block A
                                                      cache.c:28 replace
                                                  writes cached = &block B (was &block A)
                                                      cache.c:29 replace
                                                  writes block A = -1 (was 1)
                                                      cache.c:21 drop
  |> goes on
  reads block A = -1, which is freed already
      cache.c:39 look_up
    a run that passes reads 1 here
      written by thread 1 at cache.c:15 make_entry

  block A: 16 bytes, allocated by thread 1 at cache.c:14 make_entry, in malloc
           freed by thread 3 at cache.c:31 replace, in free
  block B: 16 bytes, allocated by thread 3 at cache.c:14 make_entry, in malloc
```

[This program](tests/programs/cache.c) looks up an entry, gives back the lock, and then uses the entry. Without
heisenbox it failed 3 times in 80,000 runs on a Mac, and 20 times in 100,000 on Linux.

**[Try it in your browser](https://justinraver.github.io/heisenbox/)**: the page boots the same Linux in WebAssembly,
compiles the C code that you type, and finds the schedule that breaks it.

`cache.world` is the failure as a file. `heisenbox replay` goes through it again, instruction by instruction, on any
computer: the tests compare a hash of the whole memory between macOS and Linux, arm64 and x86-64.

## What it has found

The programs are not changed, and nothing in them tells heisenbox where to look.

@@SOFTWARE@@

SQLite's developers could [not reproduce the WAL-reset bug](https://www.sqlite.org/wal.html#walresetbug) without a
special hook in the code; Phil Eaton later found
[a way without one](https://theconsensus.dev/p/2026/08/23/another-look-at-sqlite-wal-reset.html). Here it takes a test in
which one thread writes and another one makes checkpoints: [bench/sqlite/wal.c](bench/sqlite/wal.c).

## Try it

```
curl -L https://github.com/JustinRaver/heisenbox/releases/latest/download/heisenbox-macos-arm64.tar.gz | tar xz
```

There is also `heisenbox-linux-arm64` and `heisenbox-linux-x86_64`. Nothing else has to be installed.

### Build the program for the box

It has to be a program for Linux on RISC-V. For most compilers this is an option. The [examples](examples) are small
programs with a race.

**C and C++**, here with [zig](https://ziglang.org), which brings all the libraries (`pip install ziglang` is enough):

```
zig cc -target riscv64-linux-musl -static -g -O1 -o cache cache.c
zig c++ -target riscv64-linux-musl -static -g -O1 -o queue queue.cpp
heisenbox test ./cache
```

**Rust**

```
rustup target add riscv64gc-unknown-linux-musl
rustc -g -O --target riscv64gc-unknown-linux-musl -C target-feature=+crt-static -C linker=rust-lld withdraw.rs
heisenbox test ./withdraw
```

**Go**

```
GOOS=linux GOARCH=riscv64 go build withdraw.go
heisenbox test --env GOMAXPROCS=4 ./withdraw
```

**Python, or whatever there is a container image for** (this needs Docker to fetch the image)

```
heisenbox test --image python:3.14-alpine --add pool.py python3 /box/pool.py
```

With Python 3.13 to 3.15 the story names the lines of the script.

**Several processes.** They are threads like all others, whether they share memory, files, pipes or sockets. This
starts a PostgreSQL server once, and then tests two clients that sign up at the same moment:

```
heisenbox test --image postgres:18-alpine --setup "$(cat setup.sh)" --add signup.sh /box/signup.sh
```

### What a test looks like

A test fails if it exits with another code than 0, is killed by a signal, or hangs. So the program should check its
result at the end. A few threads with a few operations are enough for most races, and the smaller the test, the
faster the search. Sleeping costs nothing: when all threads wait, the clock jumps.

The exit code is 1 if a failure was found and 0 if not. The search does the same on every computer and with any number
of processors, so it can run in continuous integration without being flaky itself. `--json` prints the whole story for
tools and coding agents. `heisenbox --help` lists all options.

## How it works

- **A computer without coincidence.** An interpreter for RISC-V that executes almost a billion instructions per second
  on an Apple M5. Its clock is the number of executed instructions. The same start leads to the same state, always.
- **A real Linux.** The kernel has a few hooks: it asks the machine which thread to run. Programs, libraries and
  system calls are the real ones. It boots in less than a tenth of a second.
- **The right places to stop.** One observed run shows which memory the threads share, and which locks they held. Only
  there can another order change something.
- **A search that learns.** It tries single switches, random orders, and variations of orders in which two instructions
  met as they had never met before.
- **The shortest schedule.** Most failures need one or two switches. The rest is taken away.
- **The story.** The failure runs once more under observation, next to a run that passes. That shows which value was
  wrong, who wrote it, and where. Random programs that know the truth about themselves [check](tests/truth.py) that
  every sentence is right.

[docs/DESIGN.md](docs/DESIGN.md) explains each part.

## How well it searches

@@SCTBENCH@@

[docs/BENCHMARKS.md](docs/BENCHMARKS.md) has all numbers, and how to repeat them.

## Limits

- **One processor.** Threads take turns. A failure that needs two processors which see memory in a different order (a
  missing memory barrier) does not happen here.
- **RISC-V builds only.** A bug in code that exists only for x86 or arm64 is not there.
- **No proof.** "No failure found" is about the orders that were tried.
- **No outside world.** Only files in memory and the loopback network. What a test needs has to be in the box.
- **Signal handlers** run where their thread happens to be. heisenbox does not look for bad places to interrupt it.
- **Go** places its goroutines on threads by itself. heisenbox decides only between the threads.
- **Speed.** A small program that sorts, prints and hashes was 11 times slower than on the processor itself. A search
  runs the test thousands of times, so it should be small.

## Other tools

| | |
| --- | --- |
| [ThreadSanitizer](https://clang.llvm.org/docs/ThreadSanitizer.html) | reports data races of the order that happened, even if nothing goes wrong. It does not look for other orders, and a race between correctly locked steps is not a data race. Use both. |
| [rr](https://rr-project.org) | records a run and repeats it on the real processor, much faster and with a debugger. Its chaos mode varies the order at random. It needs Linux and access to the performance counters of the processor. |
| [Hermit](https://github.com/facebookexperimental/hermit) | makes unchanged x86-64 Linux programs deterministic, and can search for failing orders as well. |
| [Shuttle](https://github.com/awslabs/shuttle), [Loom](https://github.com/tokio-rs/loom), [Coyote](https://github.com/microsoft/coyote) | test orders inside of one language (Rust, .NET). That is much faster, but the program has to use their threads and locks, or to be rewritten for them. Loom also covers weak memory. |
| [Antithesis](https://antithesis.com) | a commercial service that runs whole systems on a deterministic machine and injects faults. [hydo](https://github.com/kakoc/hydo), [Harmony](https://github.com/pH14/harmony) and [Bedrock](https://github.com/oss-garage/bedrock) are open-source machines of this kind. |

## Build it

`make` needs clang 19 or GCC 15 and nothing else. `make guest` builds the Linux system for the box in Docker. `make test`
runs all tests in about a minute.

The source of heisenbox is under the [MIT licence](LICENSE). `guest.img` contains Linux and is under the
[GPL 2](guest/LICENSE), like the changes to it in `guest/kernel`.

Built with [Claude Code](https://claude.com/claude-code).
