# heisenbox

Searches for the order of threads that makes a program fail, repeats it every time, and shows why.

Some tests fail once in ten thousand runs, and never while you are looking. heisenbox runs such a program on a small
computer made of software. A real Linux boots on it, but nothing is left to chance: heisenbox decides which thread
runs, and can change that before any single instruction. It searches for an order that makes the program fail, takes
away every switch that is not needed for it, and prints what is left:

```
$ heisenbox test ./cache
Fails: killed by SIGABRT. Found with schedule 21, after 0.1 s. 1 decision is enough to make it
happen every time:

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

  thread 2 (look_up) is killed by SIGABRT
    [...]
    look_up  tests/programs/cache.c:39

  Run it again: heisenbox replay cache.world (2 MB, the whole box is in it)
```

[This program](tests/programs/cache.c) looks up an entry, gives back the lock, and then uses the entry. Without
heisenbox it did not fail once in [100,000 runs](docs/BENCHMARKS.md#the-examples-without-heisenbox) on a computer with
four processors. Here the 21st order that heisenbox tried made it fail. The one decision that this needs is to stop
thread 2 at line 39, although it could go on.

**[Try it in your browser](https://justinraver.github.io/heisenbox/)**: the page boots the same Linux in WebAssembly,
compiles the C code that you type, and finds the schedule that breaks it.

`cache.world` is the failure as a file. `heisenbox replay` goes through it again, instruction by instruction, also on
another computer: the tests compare a hash of the whole memory between macOS and Linux, arm64 and x86-64. The file holds
all that is in the box, also the variables of `--env`, so look at that before you give it to somebody.

## What it has found

The programs are not changed, and nothing in them tells heisenbox where to look.

| Program | Found | Schedules until then, median | Time, median | Decisions |
|---|---:|---:|---:|---:|
| SQLite 3.51.2, WAL-reset bug | 20 of 20 | 2,865 (501 to 19,041) | 15.5 s | 2 to 5 |
| SQLite 3.51.3, the bug is fixed | 0 of 20 | none in 100,000 | 595 s |  |
| PostgreSQL 18, two sign-ups | 20 of 20 | 13 (5 to 43) | 23.8 s | 1 to 11 |
| Python 3.14, connection pool | 19 of 20 | 2,169 (740 to 9,937) | 106.0 s | 3 to 17 |
| Go, two withdrawals | 20 of 20 | 490 (213 to 1,114) | 1.0 s | 1 |
| Rust, two withdrawals | 20 of 20 | 216 (207 to 222) | 0.3 s | 1 |

Each row stands for 20 searches with different seeds and at most 10,000 runs (SQLite: 100,000), on a computer with four
Arm cores.

SQLite's developers could [not reproduce the WAL-reset bug](https://www.sqlite.org/wal.html#walresetbug) without a
special hook in the code; Phil Eaton later found
[a way without one](https://theconsensus.dev/p/2026/08/23/another-look-at-sqlite-wal-reset.html). heisenbox needs only a
test in which one thread writes and another one makes checkpoints: [bench/sqlite/wal.c](bench/sqlite/wal.c).

## Try it

This fetches the examples and the program, for macOS 13 or later on Apple silicon. For Linux there are
`heisenbox-linux-arm64` and `heisenbox-linux-x86_64`.

```
git clone https://github.com/JustinRaver/heisenbox && cd heisenbox
curl -L https://github.com/JustinRaver/heisenbox/releases/latest/download/heisenbox-macos-arm64.tar.gz | tar xz
export PATH="$PWD/heisenbox-macos-arm64:$PATH"
```

The folder contains the program and `guest.img`, the Linux for the box. Nothing else has to be installed. macOS blocks
the program if you download the file with a browser; `xattr -dr com.apple.quarantine heisenbox-macos-arm64` permits it.

### Build the program for the box

It has to be a program for Linux on RISC-V. For most compilers this is an option.

**C and C++**, here with [zig](https://ziglang.org), which brings all the libraries (`brew install zig`, or write
`uvx --from ziglang python-zig` instead of `zig`). zig removes every `assert()` from `-O1` on; `-UNDEBUG` keeps them.

```
zig cc -target riscv64-linux-musl -static -g -O1 -UNDEBUG -o cache tests/programs/cache.c
heisenbox test ./cache

zig c++ -target riscv64-linux-musl -static -g -O1 -UNDEBUG -o queue examples/queue.cpp
heisenbox test ./queue
```

**Rust**

```
rustup target add riscv64gc-unknown-linux-musl
rustc -g -O --target riscv64gc-unknown-linux-musl -C target-feature=+crt-static -C linker=rust-lld examples/withdraw.rs
heisenbox test ./withdraw
```

**Go**

```
GOOS=linux GOARCH=riscv64 go build examples/go/withdraw.go
heisenbox test ./withdraw
```

heisenbox sets `GOMAXPROCS=4` for a Go program. The box has one processor, and there Go would run all goroutines on one
thread.

**Python, or another container image that there is for riscv64** (this needs Docker to fetch the image)

```
heisenbox test --image python:3.14-alpine --setup 'python3 -c "import traceback"' \
  --add examples/pool.py python3 /box/pool.py
```

With Python 3.13 to 3.15 the story shows the lines of the scripts, in the order in which they ran:

```
  thread 2 (Thread-1 (take))
      pool.py:23  if self.free == 0:
      pool.py:25  connection = self.connect()
      pool.py:20  return object()
      || is stopped before
          pool.py:20 Pool.connect
  [...]
  thread 3 (Thread-2 (take))
      pool.py:23  if self.free == 0:
        a run that passes goes on with pool.py:24 here
      pool.py:25  connection = self.connect()
      pool.py:20  return object()
      pool.py:26  self.free -= 1
      pool.py:27  self.used.append(connection)
      pool.py:28  return connection
  [...]
  thread 2 (Thread-1 (take))
      pool.py:26  self.free -= 1
      pool.py:27  self.used.append(connection)
      pool.py:28  return connection
  [...]
  thread 1 (main)
      pool.py:37  print(len(pool.used), 'connections of 1 are in use')
      pool.py:38  assert len(pool.used) <= 1
```

Python alone needs 60 million instructions before the first line of a script, so this takes one or two minutes and not a
second. `--setup` runs once before the tests: here it compiles the modules that Python loads when a script fails. Set
`sys.setswitchinterval(1e-6)` in your test, as CPython's own tests do. Otherwise a thread of Python that computes keeps
the others waiting for 5 ms.

**Several processes** work, too, whether they share memory, files, pipes or sockets. This starts a PostgreSQL server
once, and then tests two clients that sign up at the same moment:

```
heisenbox test --image postgres:18-alpine --setup "$(cat examples/postgres/setup.sh)" \
  --add examples/postgres/signup.sh /box/signup.sh
```

### What a test looks like

A test fails if it exits with another code than 0, is killed by a signal, or hangs. So the program should check its
result at the end, for example with `assert`. A few threads with a few operations are enough for most races, and the
smaller the test, the faster the search. Sleeping costs nothing: when all threads wait, the clock jumps.

The exit code is 1 if a failure was found and 0 if not. The search does the same on every computer and with any number
of processors, so it can run in continuous integration without being flaky itself. `--json` prints the whole story for
tools and coding agents ([docs/JSON.md](docs/JSON.md)). `heisenbox --help` lists all options.

### For coding agents

[skills/heisenbox](skills/heisenbox/SKILL.md) tells an agent when to use heisenbox, how to build a program for the box,
how to read the story, and how to check the repair. In Claude Code:

```
/plugin marketplace add JustinRaver/heisenbox
/plugin install heisenbox@heisenbox
```

Other agents that know [skills](https://agentskills.io) can use the same folder.

## How it works

- **A computer without coincidence.** An interpreter for RISC-V that executes almost a billion instructions per second
  on an Apple M5. Its clock is the number of executed instructions. The same start leads to the same state, always.
- **A real Linux.** The kernel has a few hooks: it asks the machine which thread to run. Programs, libraries and
  system calls are the real ones. It boots in less than a tenth of a second.
- **The right places to stop.** One observed run shows where the threads use the same memory, which locks they hold, and
  where they call the kernel. Only there can another order change something.
- **A search that learns.** It tries single switches, random orders, and variations of orders in which two instructions
  met as they had never met before.
- **Nothing that is not needed.** Most failures need one or two decisions. The rest is taken away, until the failure does
  not happen any more without any one of those that are left.
- **The story.** The failure runs once more under observation, next to a run that passes. That shows which value was
  wrong, who wrote it, and where. Random programs that know the truth about themselves [check](tests/truth.py) that
  every sentence is right.

[docs/DESIGN.md](docs/DESIGN.md) explains each part.

## How well it searches

[SCTBench](https://github.com/mc-imperial/sctbench) is a collection of small programs with known concurrency bugs, with
which researchers compare such searches. This is what heisenbox finds with 20 seeds and at most 10,000 runs of each
program:

| Search | Fail with every seed | Fail with at least one | All trials |
|---|---:|---:|---:|
| `guided` | 47 of 51 | 49 | 958 of 1,020 |
| `pct` | 41 of 51 | 46 | 872 of 1,020 |
| `random` | 39 of 51 | 45 | 837 of 1,020 |

`pct` ([Burckhardt et al.](docs/DESIGN.md#literature)) and `random` are simpler searches on the same machine. The
hardest program is SafeStack, which none of the searches in [two](https://www.doc.ic.ac.uk/~afd/papers/2016/TOPC.pdf)
[comparisons](https://www.comp.nus.edu.sg/~gregory/papers/asplos24.pdf) found. With up to a million runs, `guided` finds
it with 19 of 20 seeds.

The guided search was tuned with the same programs, but with other seeds. [docs/BENCHMARKS.md](docs/BENCHMARKS.md) says
how, and has the numbers of every program next to those that others have published.

## Limits

- **One processor.** Threads take turns. A failure that needs two processors which see memory in a different order (a
  missing memory barrier) does not happen here.
- **RISC-V builds only.** A bug in code that exists only for x86 or arm64 is not there.
- **No proof.** "No failure found" is about the orders that were tried.
- **No outside world.** Only files in memory and the loopback network. What a test needs has to be in the box.
- **Signal handlers** run where their thread happens to be. heisenbox does not look for bad places to interrupt it.
- **Go** places its goroutines on threads by itself. heisenbox decides only between the threads.
- **Speed.** A small program that sorts, prints and hashes was 16 times slower than on the processor itself. A search
  runs the test thousands of times, so it should be small.

## Other tools

| | |
| --- | --- |
| [ThreadSanitizer](https://clang.llvm.org/docs/ThreadSanitizer.html) | reports data races of the order that happened, even if nothing goes wrong. It does not look for other orders, and a race between correctly locked steps is not a data race. Use both. |
| [rr](https://rr-project.org) | records a run and repeats it on the real processor, much faster and with a debugger. Its chaos mode varies the order at random. It needs Linux and access to the performance counters of the processor. |
| [Hermit](https://github.com/facebookexperimental/hermit) | makes unchanged x86-64 Linux programs deterministic. It can also search for orders that fail, and compare one with an order that passes to find where they differ. |
| [Shuttle](https://github.com/awslabs/shuttle), [Loom](https://github.com/tokio-rs/loom), [Coyote](https://github.com/microsoft/coyote) | test orders inside of one language. That is much faster. A Rust program has to use the threads and locks of Shuttle or Loom, and Loom also covers weak memory. Coyote rewrites the compiled .NET program by itself. |
| [Antithesis](https://antithesis.com) | a commercial service that runs whole systems on a deterministic machine and injects faults. [hydo](https://github.com/kakoc/hydo), [Harmony](https://github.com/pH14/harmony) and [Bedrock](https://github.com/oss-garage/bedrock) are open-source machines of this kind. |

## Build it

`make` needs clang 19 or GCC 15 and nothing else. `make guest` builds the Linux system for the box in Docker. `make test`
runs all tests in about a minute.

The source of heisenbox is under the [MIT licence](LICENSE). `guest.img` contains Linux and is under the
[GPL 2](guest/LICENSE), like the changes to it in `guest/kernel`.

Built with [Claude Code](https://claude.com/claude-code).
