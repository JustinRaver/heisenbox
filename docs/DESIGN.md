# How heisenbox works

A race condition needs a certain order of events. On a real computer that order comes from
the clock, from interrupts, from other cores and from whatever else is running, so a test
cannot ask for it. heisenbox runs the program on a computer that has none of these, and
decides itself which thread runs at which instruction.

```
 your program, its libraries, other processes        unchanged
 ──────────────────────────────────────────────
 Linux 6.18                                          asks "who runs next?"
 ──────────────────────────────────────────────
 a RISC-V processor, memory, a clock                 src/cpu.c, src/mmu.c, src/machine.c
 the order of the threads                            src/schedule.c
 ──────────────────────────────────────────────
 looks for an order that fails                       src/profile.c, src/search.c
 makes it as short as possible                       src/shrink.c
 tells the story                                     src/watch.c, src/explain.c, src/report.c
```

## A computer without coincidence

`src/cpu.c` and `src/interp.inc` interpret RV64GC with supervisor and user mode and Sv39
paging: one hart, no devices. Everything the guest can observe is a function of the state of
the machine and of the number of instructions executed so far.

- **Time** is that number: one instruction takes one nanosecond. When every thread waits, the
  clock jumps to the next alarm, so a test that sleeps for a minute takes no time at all.
- **Interrupts** come from the clock and from the scheduler described below. Both arrive before
  an exact instruction, not "soon".
- **Random numbers** of the guest kernel come from a seed in the device tree.
- **Floating point** uses the host's unit only where IEEE 754 leaves no freedom. Everything else
  (NaN payloads, flags, conversions, fused operations where hosts differ) is computed with
  integers in `src/softfp.c`.

So two runs do not merely end the same way. They pass through the same states, and a hash over
all registers and the whole memory at the end is the same on a Mac with an M5, on Linux for
arm64 and on Linux for x86-64. The tests compare these hashes.

The interpreter is a chain of tail calls: each decoded instruction holds the address of its
handler, and each handler jumps to the next one (`musttail`, `preserve_none`). Decoded code is
kept by physical page and thrown away when the page is written. A second copy of the
interpreter, compiled from the same file, reports every memory access and call of user code; it
runs only when something has to be observed.

Before the test starts, `machine_snapshot` remembers the machine. A run ends with a restore,
which copies back only the pages that were written. Workers are forked processes that share
the snapshot, copy on write.

## Linux on top

The guest is Linux 6.18 with a small patch (`guest/kernel/`), so programs find threads,
processes, futexes, signals, pipes, sockets, epoll and shared memory as they know them.
`guest/kernel/edit.py` lists all the edits. The important one is in the scheduler: instead of
picking the next task it hands the list of runnable tasks to the machine and gets an answer
back. Other hooks tell the machine about new threads, about programs and libraries that are
mapped (to give names to addresses later), and about the timers that threads start.

The hooks only report. A program cannot tell them from an ordinary kernel, except by the clock.

## What a schedule is

There is a *default order*: a thread keeps the processor until it has to wait, then the next
one in order of creation gets it. A schedule is the list of its departures from this order, for
example "the third time that thread 2 stands before this instruction, thread 3 runs instead". An
empty list is the default order.

- Threads are named by who created them and in which order, not by a number that depends on the
  run.
- Instructions are named by the content of their code page and their place in it, so the name
  survives another load address.
- Occasions are counted per thread, never by a clock. Therefore a list still means something
  when some entries have been removed, which is what makes shrinking possible.
- To be stopped takes a little time, even if the same thread goes on afterwards. So such stops
  are written down as well. A list that was recorded from any run leads through the same
  states again, to the last bit.

A departure can also let time pass while the thread is stopped. Then the timers of other
threads expire, and code that runs only after a timeout gets its turn.

## Where it is worth stopping

A program executes millions of instructions, and between most of them a switch changes nothing.
`src/profile.c` runs a schedule twice under observation. The first pass marks every eight bytes
of memory with who touched them; the second one finds the instructions that touch memory which
several threads use and one of them changes. These instructions, and all system calls, are the
*points* at which a thread may be stopped.

It also finds *pairs*: two instructions with which different threads touched the same memory one
after the other. A pair is *open* if the threads held no common lock, because then the other
order was possible as well.

Locks are recognized by their behaviour (`src/locks.c`), without knowing any library: a word
that a thread changes with an atomic instruction, and later changes back, was held in between.
Some locks are plain variables that are guarded by another lock; the global lock of Python is
one. A variable passes for that if a thread sets it, gives the other lock back, and clears it
later before anybody else has changed it. A wrong guess costs time but no failure is lost: closed
pairs are tried as well, only less often.

## The search

`src/search.c` tries schedules in generations. Three kinds take turns:

1. **One forced switch** in the default order, one after the other: the first time that each
   point is met, then the second time, and so on, so that no loop crowds out the rest. The
   variants are the kinds of threads that could run instead (threads with the same start function
   are of one kind), and a pause that is longer than the longest timer of the program.
2. **Random schedules**: random priorities with a few forced switches, as in PCT [1], or random
   switches. In half of them the first switch is aimed: the thread waits before one instruction of
   an open pair until another thread has passed the other one, as in race-directed testing [2].
3. **Variations** of schedules that were worth keeping. One is kept if two instructions of
   different threads met in it as they had never met before, or met a new number of times, or if it
   executed code for the first time. Pairs that have not met yet are preferred as aims.

Everything a generation tries depends only on the seed and on earlier generations. So the
result, down to the number of the schedule, does not depend on the number of workers.

`--search pct` and `--search random` switch the learning off. They use the same points and exist
for comparison.

## The shortest schedule

A failing schedule may have hundreds of departures. `src/shrink.c` looks for the shortest list
that fails in the same way:

1. Is one departure of the list enough?
2. If not, it leaves out ever smaller parts, as in delta debugging [3], until every departure
   that is left is needed.
3. It leads a departure to another thread, if that makes one or two others superfluous.
4. It looks elsewhere: all single switches of the default order, then all pairs of the first list.

This may cost as many instructions as the search did, and not more. The limit is counted in
instructions and not in seconds, so the result is the same on every computer.

## The story

`src/watch.c` runs the short schedule once more and writes down every use of shared memory, every
system call, every change of threads, and the calls to `malloc` and `free`. It does the same with
a run that passes. `src/explain.c` then chooses what to tell:

- where a thread was stopped, and what it did to the same memory just before and after,
- what the others did to that memory meanwhile, or which system calls they made,
- the last value that the failing thread read and would not have read in the run that passes, and
  who wrote it there,
- whether the memory had already been freed, by whom, and where it had been allocated.

Names of functions, variables and source lines come from the symbol table and from DWARF 2 to 5
in the files that the program has mapped (`src/symbols.c`, `src/inlines.c`), including functions
that the compiler has inlined, debug information that is compressed (`src/inflate.c`), and the
encoded names of C++ and Rust (`src/demangle.c`). These readers treat the files as hostile.

Most accesses happen inside of libraries. The story names the line of the program that led there,
followed by the library function: `main.c:31 replace, in free`.

## The file

`heisenbox test` writes a `.world` file: the files of the box, the points, the departures and the
hash of the guest system. `heisenbox replay` runs it again. It works on any computer that has the
same version of heisenbox.

## How this is tested

`make test` runs all of these; continuous integration runs them on macOS (arm64) and on Linux
(arm64 and x86-64):

- the official RISC-V instruction tests,
- five million floating-point operations against the host's unit, and every rounding mode,
- each of several programs with many schedules, each schedule twice: once with a cold and once
  with a warm instruction cache, and a third time from the list that the first run wrote down.
  The state of the whole machine must be the same,
- the symbol readers with 68,000 damaged files,
- small programs with known faults, whose whole story is checked,
- the final states of all these failures, which must be the same on all three platforms.

Another job builds everything with AddressSanitizer and UndefinedBehaviorSanitizer.

## Limits

- **One processor.** Threads take turns, at any instruction. Failures that need two processors
  to see memory in a different order (weak memory models, a missing barrier) do not happen.
- **RISC-V.** The program has to be built for `riscv64` Linux. Inline assembly and just-in-time
  compilers have to support it.
- **No proof.** "No failure found" means that these schedules did not fail. The program may still
  have a race.
- **No outside world.** There is no network and no disk, only files in memory and the loopback
  interface. What a test needs has to be in the box.
- **Speed.** A run takes many times longer than on the real processor. Tests should be small: a
  few threads and a few operations. That is what most races need anyway.
- **Languages with their own scheduler.** For Go, heisenbox decides which operating system thread
  runs. Which goroutine runs on it is decided by the Go runtime.

## Literature

1. S. Burckhardt, P. Kothari, M. Musuvathi, S. Nagarakatte. *A Randomized Scheduler with
   Probabilistic Guarantees of Finding Bugs.* ASPLOS 2010.
2. K. Sen. *Race Directed Random Testing of Concurrent Programs.* PLDI 2008.
3. A. Zeller, R. Hildebrandt. *Simplifying and Isolating Failure-Inducing Input.* IEEE TSE, 2002.
4. M. Musuvathi, S. Qadeer et al. *Finding and Reproducing Heisenbugs in Concurrent Programs.*
   OSDI 2008.
5. J. Yu, S. Narayanasamy, C. Pereira, G. Pokam. *Maple: A Coverage-Driven Testing Tool for
   Multithreaded Programs.* OOPSLA 2012.
6. D. Wolff, Z. Shi, G. J. Duck, U. Mathur, A. Roychoudhury. *Greybox Fuzzing for Concurrency
   Testing.* ASPLOS 2024.
