---
name: heisenbox
description: Finds out why a program or test with several threads or processes fails only sometimes. Use it for flaky tests, race conditions, deadlocks, hangs, lost updates and use after free in C, C++, Rust, Go, Python and other programs that run on Linux, and to check whether the fix for a race really works. It searches for the order of threads that makes the program fail, repeats it every time, and names the source lines.
license: MIT
compatibility: macOS on Apple silicon, or Linux on arm64 or x86-64. Docker is needed only for container images.
---

# Find a race with heisenbox

heisenbox runs a program in a simulated computer, decides which thread runs, and searches for an order that makes the
program fail. From the code alone you can only guess which race it is. Do not name a cause before a failing order has
shown it.

## 1. Get heisenbox

`heisenbox --help` lists the options. If the command is missing, ask the user whether you may download it:

```sh
# or heisenbox-linux-arm64, heisenbox-linux-x86_64
curl -L https://github.com/JustinRaver/heisenbox/releases/latest/download/heisenbox-macos-arm64.tar.gz | tar xz
export PATH="$PWD/heisenbox-macos-arm64:$PATH"
```

## 2. Write a small test

- It has to fail by itself: with an exit code other than 0, by a signal, or because it hangs. Check the result at the
  end, for example with `assert`.
- Two or three threads with a few operations each are enough. The smaller the test, the faster the search.
- Use the real code that is under suspicion, not a copy of what you believe that it does.
- Sleeping costs no time in the box, and it does not hide a race there.

## 3. Build it for Linux on riscv64

| Language | Command |
| --- | --- |
| C, C++ | `zig cc -target riscv64-linux-musl -static -g -O1 -UNDEBUG -o test test.c src/queue.c` (`zig c++` for C++). Without `-UNDEBUG`, zig removes every `assert()`. If there is no `zig` but `uv`: `uvx --from ziglang python-zig cc …`. |
| Rust | `rustc -g -O --target riscv64gc-unknown-linux-musl -C target-feature=+crt-static -C linker=rust-lld test.rs` |
| Go | `GOOS=linux GOARCH=riscv64 go build test.go` |
| Python, or any image for riscv64 | nothing to build: `heisenbox test --image python:3.14-alpine --add test.py python3 /box/test.py`. Set `sys.setswitchinterval(1e-6)` in the test. |

## 4. Search

```sh
heisenbox test ./test          # exit code 1: found a failure, 0: found none, 2 and 3: could not work
heisenbox test --json ./test   # the same as one JSON object
```

Add `--schedules 100000` when the first 10,000 orders show nothing, and `--workers 4` when the computer has other work to
do (otherwise all processors are used). A program that waits for the network of the host or
for files outside of the box cannot work there; put what it needs into the box with `--add` and `--setup`.

## 5. Read the story

Time goes from top to bottom. In a wide terminal each thread has a column.

- `|| is stopped before` marks the decision that makes the program fail. What the other threads do until this thread
  `|> goes on` is what must not happen at that place.
- `a run that passes reads 1 here` names a value that went wrong, and `written by` says who wrote it.
- A hang ends with `Every thread waits:` and the place where each one waits. Look for the wake-up that is missing.
- `block A+8` is the memory 8 bytes after the start of a block from `malloc`. The list below the story says which line
  allocated the block, and which line freed it.
- Name these lines (`file:line`) in your explanation. `heisenbox replay test.world` shows the same failure again and has
  the exit code 1 as well.

## 6. Check the fix

1. Build the repaired program with the same command, and run the same search with `--schedules 100000`, or with ten times
   as many schedules as the failure needed if that is more.
2. "No failure found" is no proof. It means something only because the same search found the failure before the fix.
3. A `sleep`, a retry or a longer timeout does not fix a race. heisenbox finds another order.

## What it cannot show

Failures that need two processors which see memory in a different order, bugs in code that exists only for x86 or arm64,
and badly timed signal handlers. In Go it decides between threads, not between goroutines on the same thread.
