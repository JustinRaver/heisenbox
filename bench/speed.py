#!/usr/bin/env python3
"""Usage: bench/speed.py

Runs speed.c on this processor and in the box, and compares the processor time. Both programs come from the same
version of GCC with the same options, in the compiler image: docker build -t heisenbox-toolchain guest

The time of a run without any work is taken off, so starting the program and booting Linux do not count."""
import json, pathlib, resource, subprocess, sys, tempfile

ROUNDS, REPEATS = 10, 5
here = pathlib.Path(__file__).resolve().parent


def seconds(command):
    """The processor time of the fastest of some runs. The rest was disturbed."""
    best = float('inf')
    for _ in range(REPEATS):
        before = resource.getrusage(resource.RUSAGE_CHILDREN)
        subprocess.run(command, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        after = resource.getrusage(resource.RUSAGE_CHILDREN)
        best = min(best, after.ru_utime - before.ru_utime)
    return best


def work(*command):
    return seconds([*command, str(ROUNDS)]) - seconds([*command, '0'])


if sys.argv[1:] == ['inside']:  # the container, where a program for Linux runs on every computer
    print(json.dumps(work('/out/here')))
    sys.exit()
with tempfile.TemporaryDirectory() as folder:
    container = ['docker', 'run', '--rm', '--network', 'none', '-v', f'{here}:/bench:ro', '-v', f'{folder}:/out', 'heisenbox-toolchain']
    build = ' && '.join(f'{compiler} -O2 -static -o /out/{name} /bench/speed.c'
                        for compiler, name in (('gcc', 'here'), ('riscv64-linux-gnu-gcc', 'box')))
    subprocess.run([*container, 'sh', '-c', build], check=True)
    native = json.loads(subprocess.run([*container, 'python3', '/bench/speed.py', 'inside'], check=True, capture_output=True).stdout)
    box = work(str(here.parent / 'heisenbox'), 'run', f'{folder}/box')
print(f'{ROUNDS} rounds take {native:.2f} s on the processor and {box:.2f} s in the box: {box / native:.1f} times as long')
