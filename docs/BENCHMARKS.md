# Benchmarks

All numbers were measured in public. The [Benchmark workflow](../.github/workflows/benchmark.yml) builds heisenbox and
the programs from their sources, and runs them on GitHub's free computers (4 Arm cores). [One
run](https://github.com/JustinRaver/heisenbox/actions/runs/51828066410) measured SCTBench, the examples and the speed
with commit `83854f5`, [another one](https://github.com/JustinRaver/heisenbox/actions/runs/51838936916) the real
software with commit `8e061da`. Since then the story of a failure and the command line have changed, but not the search
and not the machine. What a search finds depends only on the seed, so every computer gets the same schedules. Only the
times differ.

## SCTBench

[SCTBench](https://github.com/mc-imperial/sctbench) is a collection of programs with known concurrency bugs that
research has used since 2014. heisenbox ran 51 of them with 20 seeds and at most 10,000 runs per seed. `pct` and
`random` are the same program with simpler searches: PCT ([Burckhardt et al.
2010](https://www.microsoft.com/en-us/research/publication/a-randomized-scheduler-with-probabilistic-guarantees-of-finding-bugs/))
and a random walk. They show what the guidance is worth.

| Search | Fail with every seed | Fail with at least one | All trials |
|---|---:|---:|---:|
| `guided` | 47 of 51 | 49 | 958 of 1,020 |
| `pct` | 41 of 51 | 46 | 872 of 1,020 |
| `random` | 39 of 51 | 45 | 837 of 1,020 |

Of the 34 programs that the RFF paper has as well, these fail in every trial: `guided` 32, `pct` 26, `random` 25; in the
paper RFF 31, PERIOD 30, POS 27, PCT3 24.

**Read these numbers with care.** I chose how the guided search divides its runs between its strategies with these
same programs: I compared about ten variants with the seeds 1 to 20. The numbers here come from the seeds 101 to 120,
which had no part in that choice, but the programs are the same. So they are not those of a search that has never seen
the programs. For three of the variants I also looked at SQLite, Go and Rust [below](#real-software). Nothing in
heisenbox knows a program or its bug.

The next table shows the mean number of runs up to the first failure. "(3 of 20)" means that only three seeds
led to a failure. *Decisions* are the forced switches that are left after shortening, at best.

The four columns on the right are not my measurements. They come from appendix B of the
[RFF paper](https://www.comp.nus.edu.sg/~gregory/papers/asplos24.pdf) (Wolff et al., ASPLOS 2024; 20 trials, `*` = not
found in every trial, `-` = never). Take them as a rough orientation: those tools run native x86-64 programs and switch
only at certain operations, while heisenbox can switch at every shared memory access. So it has more places to try, and
a smaller number there does not mean less time.

| Program | guided | pct | random | Decisions | RFF | PERIOD | POS | PCT3 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| chess/InterlockedWorkStealQueue | 42 | 40 | 49 | 2 | 1 | 57 | 1 | 24* |
| chess/InterlockedWorkStealQueueWithState | 23 | 955 | 168 | 2 | 7 | 224 | 9 | 16* |
| chess/StateWorkStealQueue | 23 | 683 | 101 | 2 | 1 | 249 | 1 | 12* |
| chess/WorkStealQueue | 33 | 39 | 52 | 2 | 10 | 57 | 10 | 12 |
| conc-bugs/aget-bug2 | 27 | 8 | 8 | 1 | 1 | 9 | 1 | 1 |
| conc-bugs/pbzip2-0.9.4 | 226 | - | - | 2 | 2* | 45 | - | - |
| conc-bugs/stringbuffer-jdk1.4 | 126 | 13 (15 of 20) | 21 (15 of 20) | 2 | 15 | 27 | 18 | 195 |
| concurrent-software-benchmarks/account_bad | 184 | 2,263 | 369 | 2 | 1 | 10 | 1 | 9 |
| concurrent-software-benchmarks/bluetooth_driver_bad | 8 | 53 | 38 | 1 | 45 | 9 | 72 | 161 |
| concurrent-software-benchmarks/carter01_bad | 12 | 20 | 51 | 1 | 2 | 4* | 2 | 5 |
| concurrent-software-benchmarks/circular_buffer_bad | 14 | 9 | 8 | 2 | 2 | 3 | 2 | 5 |
| concurrent-software-benchmarks/deadlock01_bad | 12 | 32 | 43 | 1 | 5 | 3 | 4 | 20 |
| concurrent-software-benchmarks/queue_bad | 9 | 10 | 6 | 2 | 1 | 4 | 1 | 12 |
| concurrent-software-benchmarks/reorder_10_bad | 16 | 3,665 (8 of 20) | 5,408 (3 of 20) | 1 | 6 | 27 | - | 2356 |
| concurrent-software-benchmarks/reorder_20_bad | 24 | 4,381 (12 of 20) | 4,907 (1 of 20) | 1 | 6 | 39 | - | 2128 |
| concurrent-software-benchmarks/reorder_3_bad | 15 | 751 | 1,362 | 1 | 7 | 6 | 223 | 241 |
| concurrent-software-benchmarks/reorder_4_bad | 15 | 2,137 | 2,540 (18 of 20) | 1 | 6 | 9 | 1464 | 395 |
| concurrent-software-benchmarks/reorder_5_bad | 14 | 2,832 (16 of 20) | 4,099 (19 of 20) | 1 | 6 | 12 | 4377* | 1126 |
| concurrent-software-benchmarks/stack_bad | 11 | 8 | 11 | 1 | 2 | 8 | 2 | 2 |
| concurrent-software-benchmarks/token_ring_bad | 35 | 20 | 240 | 2 | 5 | 2 | 7 | 8 |
| concurrent-software-benchmarks/twostage_100_bad | 96 | - | - | 1 | 56 | 690 | - | 3888* |
| concurrent-software-benchmarks/twostage_bad | 18 | 30 | 122 | 1 | 8 | 4 | 15 | 9 |
| concurrent-software-benchmarks/wronglock_3_bad | 9 | 151 | 272 | 1 | 1 | 5 | 1 | 40 |
| concurrent-software-benchmarks/wronglock_bad | 9 | 387 | 258 | 1 | 1 | 4 | 1 | 88 |
| inspect_benchmarks/qsort_mt | 383 | 501 | 432 | 1 | 322 | 27 | 646 | 3838 |
| inspect_examples/ctrace-test | 8 | 9 | 10 | 1 | 1 | 3 | 1 | 1 |
| parsec-2.0/streamcluster2 | 5 | 3 | 4 | 1 |  |  |  |  |
| radbench/bug1 | - | - | 1,336 (1 of 20) | 7 |  |  |  |  |
| radbench/bug2 | 1,804 (17 of 20) | 8,644 (1 of 20) | - | 3 |  |  |  |  |
| radbench/bug3 | 18 | 26 | - | 1 |  |  |  |  |
| radbench/bug4 | 103 | 85 | 8 | 3 | 163 | - | 216 | 15599* |
| radbench/bug5 | - | - | - |  | - | - | - | - |
| radbench/bug6 | 7 | 8 | 5 | 1 | 4 | 24 | 11 | 61 |
| safestack/bug1 | 7,355 (1 of 20) | - | - | 17 | - | - | - | - |
| splash2/barnes | 4 | 4 | 4 | 1 | 3 | 2 | 2 | - |
| splash2/fft | 3 | 4 | 4 | 1 | 1 | 2 | 1 | 1 |
| splash2/lu | 3 | 4 | 3 | 1 | 1 | 2 | 1 | - |

The other 14 programs fail in the first run, whatever the seed: arithmetic_prog_bad, din_phil2_sat, din_phil3_sat,
din_phil4_sat, din_phil5_sat, din_phil6_sat, din_phil7_sat, fsbench_bad, lazy01_bad, phase01_bad, streamcluster,
streamcluster3, sync01_bad, sync02_bad.

### The hard ones

- **safestack** needs a rare chain of switches between three threads. None of the searches compared in 2016 and 2024
  found it (Thomson et al., Wolff et al.). With up to a million runs, `guided` finds it with 19 of 20 seeds, after 7,355
  to 361,079 runs (median 141,261, 43 seconds). `pct` and `random` do not find it with any of the 20 seeds.
- **radbench/bug1** is about a null pointer, and according to its authors the engine checks for that, so this bug
  cannot make the test fail. `random` once met another race of the same engine (SpiderMonkey, 2009): a new node of the
  tree of properties can be seen by other threads before its `parent` is set, and then an assertion fails.
- **radbench/bug5** is about `PR_Interrupt`, which this test never calls.

### What was changed

The set is that of the [study by Thomson, Donaldson and Betts](https://www.doc.ic.ac.uk/~afd/papers/2016/TOPC.pdf) plus
radbench bug3 to bug5, without `ferret`, which needs a library that I did not port. All programs are built for RISC-V
with `-O1`. Some were written for x86 or for older compilers and need [small patches](../bench/sctbench/patches), such
as a missing `return` or the atomic operations of an old barrier. Two report through an added check what would otherwise
go unnoticed: a use after free (`ctrace-test`), and a wrong result (`streamcluster2`).
[programs.tsv](../bench/sctbench/programs.tsv) describes the bug of each program.

## Real software

With 20 seeds each, and at most 10,000 runs per seed (SQLite: 100,000):

| Program | Found | Schedules until then, median | Time, median | Decisions |
|---|---:|---:|---:|---:|
| SQLite 3.51.2, WAL-reset bug | 20 of 20 | 2,865 (501 to 19,041) | 15.5 s | 2 to 5 |
| SQLite 3.51.3, the bug is fixed | 0 of 20 | none in 100,000 | 595 s |  |
| PostgreSQL 18, two sign-ups | 20 of 20 | 13 (5 to 43) | 23.8 s | 1 to 11 |
| Python 3.14, connection pool | 19 of 20 | 2,169 (740 to 9,937) | 106.0 s | 3 to 17 |
| Go, two withdrawals | 20 of 20 | 490 (213 to 1,114) | 1.0 s | 1 |
| Rust, two withdrawals | 20 of 20 | 216 (207 to 222) | 0.3 s | 1 |

- **SQLite.** [bench/sqlite/wal.c](../bench/sqlite/wal.c): one thread commits four transactions, another one makes
  four checkpoints. At the end the database has to be intact, with all rows. 3.51.2 has the
  [WAL-reset bug](https://www.sqlite.org/wal.html#walresetbug), 3.51.3 is the version that fixes it.
- **PostgreSQL.** [Two clients](../examples/postgres/signup.sh) sign up with the same name at the same moment. This is a
  mistake of the application: the table has no unique index. The server and both clients run in the box.
- **Python, Go, Rust.** The small programs in [examples](../examples).

## The examples without heisenbox

How often do the example of the README and those of the [live page](https://justinraver.github.io/heisenbox/) fail when
they simply run? [bench/often.sh](../bench/often.sh) ran each 100,000 times on a computer with four processors:

| Program | Failed runs of 100,000 |
|---|---:|
| [cache.c](../tests/programs/cache.c), the example of the README | 0 |
| [cache.c](../web/examples/cache.c) | 0 |
| [stack.c](../web/examples/stack.c) | 0 |
| [transfer.c](../web/examples/transfer.c) | 58 (all hung) |
| [queue.c](../web/examples/queue.c) | 6 (all hung) |
| [answer.c](../web/examples/answer.c) | 0 |
| [once.c](../web/examples/once.c) | 401 |

On another computer of the same kind these numbers can be very different. That is the problem with such failures.

## Speed

[bench/speed.py](../bench/speed.py) runs a small program that sorts, prints and hashes: 0.21 s on the processor itself,
3.50 s in the box, 16 times as long.

## Repeat it

```
docker build -t heisenbox-toolchain guest
bench/sctbench/build.sh build/sctbench
python3 bench/sctbench/run.py build/sctbench --seeds 5
```

`--search pct` and `--search random` select the other searches. For the real software, `bench/sqlite/build.sh build/try`
and `examples/try.sh build/try` build the programs, and `python3 bench/software.py build/try` runs them. `python3
bench/speed.py` measures the speed. Your own copy of the repository can run the whole workflow on GitHub.
