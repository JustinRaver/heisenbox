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
interpreter, compiled from the same file, reports every memory access and call of the program, and
what the kernel reads and writes in the program's memory; it runs only when something has to be
observed.

Before the test starts, `machine_snapshot` remembers the machine. A run ends with a restore,
which copies back only the pages that were written. Workers are forked processes that share
the snapshot, copy on write.

## Linux on top

The guest is Linux 6.18 with a small patch (`guest/kernel/`), so programs find threads,
processes, futexes, signals, pipes, sockets, epoll and shared memory as they know them.
`guest/kernel/edit.py` lists all the edits. The important one is in the scheduler: instead of
picking the next task it hands the list of runnable tasks to the machine and gets an answer
back. That includes threads with a real-time policy (`SCHED_FIFO`, `SCHED_RR`): on one processor they
would always go first, but on a computer with several processors the others run at the same time.

Other hooks tell the machine about new threads, about programs and libraries that are
mapped (to give names to addresses later), about the timers that threads start, about pages of
memory that the kernel takes back or copies, and where it keeps the time. They only report. A program
cannot tell this kernel from an ordinary one, except by the clock.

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

The kernel works for the threads as well. What it reads and writes during a system call counts for
the instruction that makes the call, so `read()` into a buffer is a write to it. `munmap`, and
`mprotect` or `madvise` where they take something away, count as writes to all of the memory: that is
how a large block that is freed too early gets found.

It also finds *pairs*: two instructions with which different threads touched the same memory one
after the other. A pair is *open* if the threads held no common lock, because then the other
order was possible as well.

Locks are recognized by their behaviour (`src/locks.c`), without knowing any library: a word
that a thread changes with an atomic instruction, and later changes back, was held in between.
Some locks are plain variables that are guarded by another lock; the global lock of Python is
one. A variable passes for that if a thread sets it, gives the other lock back, and clears it
later before anybody else has changed it. A wrong guess costs time but no failure is lost: closed
pairs are tried as well, only less often.

Most of these points are in the libraries: `tests/programs/counter.c`, two threads that spend money
from one account, has 88 of them. So points have *ranks*. The first rank is for those that are part of
an open pair and stand in the user's own source code, or in a function that this code calls
directly: 7 of the 88. The debug information tells whose code it is: paths of the C library, of compilers
and of package folders are known, and a program in Go tells itself where Go was installed.
The second rank is for all other points of open pairs, the third one for the rest. A program without
debug information has no points of the first rank, and nothing else changes for it.

## The search

`src/search.c` tries schedules in generations. Three kinds take turns:

1. **One forced switch** in the default order, one after the other: the first time that each
   point is met, then the second time, and so on, so that no loop crowds out the rest. The
   variants are the kinds of threads that could run instead (threads with the same start function
   are of one kind), and a pause that is longer than the longest timer of the program.
2. **Random schedules**: random priorities with a few forced switches, as in PCT [1], or random
   switches, most of them only at points of the first rank. In half of the former the first switch is aimed:
   the thread waits before one instruction of an open pair until another thread has passed the other
   one, as in race-directed testing [2].
3. **Variations** of schedules that were worth keeping. One is kept if two instructions of
   different threads met in it as they had never met before, or met a new number of times, or if it
   executed code for the first time. Pairs that have not met yet are preferred as aims. Some variations
   repeat only the beginning, and go on at random from there.

Three of four switches are placed at points of the first rank, the others at all points: the fault can
be in a library, and a long loop in the user's code must not crowd out everything else. The first 512
schedules are mostly of the first two kinds, because there is little to vary yet.

All three are needed. Most faults are found by a single switch. SafeStack, a lock-free stack that
is known for its fault, needs three threads and at least five switches at the right places among a
few lines. Random switches there made schedules that came close, and variations of those reached
the failure, after tens of thousands of schedules.

Everything a generation tries depends only on the seed and on earlier generations. So the
result, down to the number of the schedule, does not depend on the number of workers.

`--search pct` and `--search random` switch the learning off. They use the same points and exist
for comparison.

## What it means to hang

If every thread waits and no timer is set, that is a deadlock, and there is nothing to argue about.

A thread can also wait in a loop: it looks at a variable again and again, and nobody will ever change
it. `src/circle.c` proves that. A run that takes unusually long is watched for a moment. If a thread
comes back to a state in which its registers and its own memory have been before, and in between

- nothing has changed that it shares with other threads,
- nobody has read the clock, neither its register nor the page where the kernel keeps the time of
  the last tick,
- the kernel was only asked for things that leave no trace, such as `sched_yield`,

then it will do the same for ever. If that is true for every thread that can run, and no other thread
waits with a time limit, the program hangs, in whatever order the threads run from there on. "Its own
memory" is what no other running thread has touched while it was changed. The state is compared with one
earlier state only, which is replaced after 1, 2, 4, 8 … steps [7]: that finds a circle of any length.

A time limit counts until its thread executes code of its own again, not until the time is over. The
kernel wakes up some threads later than they have asked for, by up to 64 ms, and a thread that was woken
up for nothing can sleep again with the same timer. The kernel gets another 10 ms to finish what it may
still have to do for a thread that waits. And once the program has asked for something that may happen
later without a thread that does it, such as a timer that rings again, a limit of processor time or a
network connection, there is no proof any more. All this includes the processes that a setup command has
left behind.
`tests/programs/loops.c` holds loops that go on for ever, and loops that only look like it.

Some loops cannot be recognized like that, for example one that counts its rounds, or two threads that
look at the same variable under the same mutex. For those there is a limit. A schedule with many
switches can make a correct program slow, so a rule that makes switches ends after four times the work
of a normal run (and 0.4 billion instructions). Then the plain default order has eleven times the work
of a normal run left, and two billion instructions: the way to a failure can be much longer than the way
to success. Python needs seven times as long if it has to print a traceback. What has not come to an end
by then hangs.

## The shortest schedule

A failing schedule may have hundreds of departures. `src/shrink.c` looks for the shortest list
that fails in the same way:

1. Is one departure of the list enough?
2. If not, it leaves out ever smaller parts, as in delta debugging [3], until every departure
   that is left is needed.
3. It leads a departure to another thread, if that makes one or two others superfluous.
4. It looks elsewhere: all single switches of the default order, then all pairs of the first list.
5. Pauses become as short as possible.

If the list has more than 200 departures, it looks elsewhere before step 2: among the single switches,
and among up to 4,000 random schedules with a few switches. A random walk can leave a list with 79,000
departures, where nearly every one matters, because each one changes how far the threads get until the
next. That failure in `pbzip2` turned out to need four of them.

All this may cost as many instructions as the search did, but at least 50 billion, or as many as 300
runs that fail. The limit is counted in instructions and not in seconds, so the result is the same on
every computer. An attempt that takes more than twice as many instructions as the failure is given up.

## The story

`src/watch.c` runs the short schedule once more and writes down every use of shared memory, every
system call, every change of threads, and the calls to `malloc` and `free`. It does the same with
a run that passes. `src/explain.c` then chooses what to tell:

- the last value that the failing thread read and would not have read in the run that passes, who
  wrote it, and who writes the other one there,
- where a thread was stopped, and what it did to the same memory just before and after,
- what the others did to that memory meanwhile, or which system calls they made,
- whether the memory had already been freed, by whom, and where it had been allocated,
- if a signal ended the program, what it did to which memory, and who had taken that away,
- if another process failed first, how.

### Every sentence has to be true

A wrong explanation costs more time than none. These are the places where a simple approach tells
something false:

- **The same place in the other run.** Two reads are compared only if the same thread executes the
  same instruction for the same memory, and for the same number of times. Blocks on the heap can
  have other addresses in another run, so a block is known by the thread that allocated it, by the
  path to that place, and by how many this thread had allocated there before.
- **Who wrote it.** That is asked for each byte, because neighbouring fields share a word. If the last
  known writer has written something else, then nobody is named.
- **Memory gets used again.** A page that the kernel has taken back starts a new life, and what
  happened to it before does not count any more. The same is true for a stack after its thread, and
  for a block on the heap after `free`.
- **Names depend on the moment.** After `exec` the same address means something else. So every name
  is looked up for the thread and for the moment when it used the address.

`tests/truth.py` checks this with random programs. Each statement in them that writes stores a
number that no other statement stores. So every value tells which thread wrote it, on which line and
to which variable, and each sentence of a story can be compared with the program.

### Names

Names of functions, variables and source lines come from the symbol table and from DWARF 2 to 5
in the files that the program has mapped (`src/symbols.c`, `src/dwarf.c`), including functions
that the compiler has inlined (`src/inlines.c`), debug information that is compressed
(`src/inflate.c`), and the encoded names of C++ and Rust (`src/demangle.c`). These readers treat the
files as hostile.

A variable with a structure or an array in it is named down to the member or element that has all the
bytes of the access: `queue.items[2].id` (`src/fields.c`). Where that is not certain, the name ends and
an offset follows, as in `box.mutex+4`: at a union, at bit-fields, at members that belong to the
library, at a name that a class and its base class both have, at the strings, slices and maps of Go, and
in Rust. `tests/layouts.py` checks this with random C and C++ types: the compiler writes down where it
has put each member, and the names of random bytes have to agree with that. One mistake is left that
nothing in the program shows: if a file without debug information replaces a weak variable by another
one of the same size, its members get the names of the replaced one.

Most accesses happen inside of libraries. The story names the line of the program that led there,
followed by the library function: `main.c:31 replace, in free`.

### Python, line by line

An interpreter uses its own memory all the time, so a story told in these accesses says little about
the program. For a program in Python the steps of the story are lines (`src/python.c`). That works for
CPython 3.13 to 3.15 with the global lock.

CPython keeps a chain of frames for each thread, and in each frame the address of the instruction
that comes next. It publishes a table with the offsets of these fields, for debuggers. heisenbox finds
this table in the memory of the machine. While the failure runs under observation, heisenbox watches
these few words, and the table of lines in the code object turns each new address into a line. Nothing
is loaded into the interpreter, and the program does not run differently.

- Lines of the standard library and of installed packages are left out. The line of the program that
  called them gets their name: `pool.py:33 <module>, in Thread.start`.
- Where a thread first goes another way than in the run that passes, the story names the line that
  comes there instead.
- Up to 48 lines are all shown. Of more lines the story keeps those around the stops, around the
  differences and at the end, and says how many it leaves out.

`tests/python_truth.py` runs small programs with calls, generators, classes, threads, futures,
coroutines, processes and recursion twice: once under Python's own `sys.settrace`, and once so that
heisenbox tells the story. Each thread has to go over the same lines in the same order.

## The file

`heisenbox test` writes a `.world` file: the files of the box, the points, the departures and the
hash of the guest system. `heisenbox replay` runs it again. It works on any computer that has the
same version of heisenbox.

## In the browser

heisenbox is C without dependencies, so it also runs as WebAssembly (`web/`). The page boots the
same Linux, compiles what is in the editor with a compiler that runs in the box, too, and looks for a
schedule in a background thread. It finds the same failures with the same numbers: a `.world` file
from the page is identical to one from the command line, byte for byte. The interpreter needs the
tail calls of WebAssembly 3 and is about half as fast there.

## How this is tested

`make test` runs all of these; continuous integration runs them on macOS (arm64) and on Linux
(arm64 and x86-64):

- the official RISC-V instruction tests,
- five million floating-point operations against the host's unit, and every rounding mode,
- each of several programs with many schedules, each schedule twice: once with a cold and once
  with a warm instruction cache, and a third time from the list that the first run wrote down.
  The state of the whole machine must be the same,
- the symbol readers with 100,000 damaged files,
- small programs with known faults, whose whole story is checked,
- the stories of random programs that know the truth about themselves, the names of members in random
  types, and the lines of Python programs (see above),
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
- **Signal handlers.** A signal arrives where its thread stands at that time. heisenbox does not
  look for places where a handler disturbs the thread that it interrupts.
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
7. R. P. Brent. *An Improved Monte Carlo Factorization Algorithm.* BIT 20, 1980.
