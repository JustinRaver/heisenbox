#!/usr/bin/env python3
"""python_truth.py [--image IMAGE]... [NAME...]: checks the lines of Python that a story shows.

Runs small programs in the box twice: once under Python's own sys.settrace, and once so that heisenbox
explains their failure. Every thread must have gone over the same lines in the same order. Needs docker.
"""
import argparse
import concurrent.futures
import json
import os
import pathlib
import subprocess
import sys
import tempfile

HEISENBOX = pathlib.Path(__file__).resolve().parent.parent / 'heisenbox'
IMAGES = ['python:3.13-alpine', 'python:3.14-alpine', 'python:3.15-alpine']

# Each of them fails in the default order and goes over few enough lines that the story shows them all.
PROGRAMS = {
    'calls': '''
def twice(x):
    return x * 2


def deep(n):
    if n == 0:
        raise KeyError(n)
    deep(
        n - 1,
    )


total = 0
for i in range(3):
    total += twice(i)
try:
    deep(3)
except KeyError as error:
    total += 1
finally:
    total -= 1
print(total, [twice(x) for x in range(3)], sorted([3, 1, 2], key=lambda x: -x))
raise SystemExit(3)
''',
    'generators': '''
def numbers(n):
    try:
        for i in range(n):
            got = yield i
            if got:
                print(got)
    finally:
        print('over')


def both():
    yield from numbers(2)
    yield 9


for x in both():
    print(x)
g = numbers(5)
next(g)
g.send('hello')
g.close()
print(sum(i * i for i in range(3)))
raise SystemExit(3)
''',
    'classes': '''
import functools


class Door:
    """A context."""
    count = 0

    def __enter__(self):
        Door.count += 1
        return self

    def __exit__(self, kind, value, trace):
        print(kind)
        return True

    @functools.cached_property
    def color(self):
        return 'red'

    @property
    def open(self):
        return (
            self.count
            > 0
        )


with Door() as door:
    print(door.color, door.open)
    assert not door.open, 'closed'
match door.color, 1:
    case 'blue', _:
        print('blue')
    case ('red', n) if n > 0:
        print('red')
raise SystemExit(3)
''',
    'loops': '''
i = 0
while True:
    i += 1
    if i % 2:
        continue
    if i > 3:
        break
else:
    print('never')
for i in range(2):
    for j in range(2): print(i, j)
else:
    print('done')
x = 1 if i else 2; y = 3
squares = {
    k: k * k
    for k in range(3)
    if k % 2
}
raise SystemExit(3)
''',
    'threads': '''
import threading

results = []


def work(n):
    for i in range(n):
        results.append(i)
    if n == 2:
        return
    raise ValueError(n)


threading.excepthook = lambda args: results.append(-1)
threads = [threading.Thread(target=work, args=(n,)) for n in (2, 3)]
for t in threads:
    t.start()
for t in threads:
    t.join()
raise SystemExit(len(results))
''',
    'futures': '''
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass


@dataclass(order=True)
class Point:
    x: int
    y: int = 0

    def norm(self):
        return self.x ** 2 + self.y ** 2


def job(n):
    p = Point(n)
    if n == 1:
        raise OSError(n)
    return p.norm()


with ThreadPoolExecutor(1) as pool:
    futures = [pool.submit(job, n) for n in range(3)]
    for f in futures:
        print(f.exception() or f.result())
raise SystemExit(3)
''',
    'async': '''
import asyncio


async def child(name):
    await asyncio.sleep(0)
    print(name)
    return name


async def main():
    first = await child('a')
    async with asyncio.timeout(5):
        others = await asyncio.gather(child('b'), child('c'))
    return first, others


print(asyncio.run(main()))
raise SystemExit(3)
''',
    'processes': '''
import os

readable, writable = os.pipe()
pid = os.fork()
if pid == 0:
    os.write(writable, b'child')
    raise SystemExit(0)
print(os.read(readable, 100))
os.waitpid(pid, 0)
raise SystemExit(3)
''',
    'recursion': '''
import functools


@functools.lru_cache
def fib(n):
    if n < 2:
        return n
    return fib(n - 1) + fib(n - 2)


def even(n):
    return n == 0 or odd(n - 1)


def odd(n): return n != 0 and even(n - 1)


print(fib(5), even(4))
raise SystemExit(3)
''',
}

# Follows every instruction. A line counts when a function goes from one line to another, begins there or goes on there
# after it has waited, but not if its caller stands in the same line, as with a lambda. The line of a `def` is left out.
TRACER = '''
import json, os, sys, threading
path, threads = '/box/program.py', {}

def depth(frames, frame):
    return max((i for i, (other, _) in enumerate(frames, 1) if other is frame), default=0)

def trace(frame, event, argument):
    code, line = frame.f_code, frame.f_lineno
    if code.co_filename != path:
        return None
    frame.f_trace_opcodes = True
    if event != 'opcode' or not line:
        return trace
    first = code.co_firstlineno
    if line == first and code.co_name != '<module>' and any(other not in (None, first) for _, _, other in code.co_lines()):
        return trace
    frames, lines = threads.setdefault((os.getpid(), threading.get_native_id()), ([], []))
    known, caller = depth(frames, frame), frame
    while not known and (caller := caller.f_back):
        known = depth(frames, caller)
    del frames[known:]
    if not frames or frames[-1][0] is not frame:
        frames.append([frame, None])
    if frames[-1][1] != line:
        frames[-1][1] = line
        if len(frames) < 2 or frames[-2][1] != line:
            lines.append([code.co_qualname, line])
    return trace

source = open(path).read()
threading.settrace(trace)
sys.settrace(trace)
try:
    exec(compile(source, path, 'exec'), {'__name__': '__main__'})
finally:
    sys.settrace(None)
    mine = {thread: lines for (process, thread), (_, lines) in threads.items() if process == os.getpid()}
    print('\\nLINES ' + json.dumps(mine), flush=True)
'''


def call(*arguments):
    return subprocess.run([HEISENBOX, *map(str, arguments)], capture_output=True, text=True, timeout=600)


def check(image, name):
    with tempfile.TemporaryDirectory() as folder:
        program, tracer = pathlib.Path(folder, 'program.py'), pathlib.Path(folder, 'tracer.py')
        program.write_text(PROGRAMS[name])
        tracer.write_text(TRACER)
        traced = call('run', '--image', image, '--add', program, '--add', tracer, 'python3', '/box/tracer.py')
        told = call('test', '--json', '--workers', 1, '--save', f'{folder}/program.world', '--image', image, '--add', program,
                    'python3', '/box/program.py')
    by_thread = {}
    for line in traced.stdout.splitlines():
        if line.startswith('LINES '):
            by_thread |= json.loads(line.removeprefix('LINES '))
    expected = [by_thread[thread] for thread in sorted(by_thread, key=int)]
    steps = json.loads(told.stdout)['failure']['steps']
    if any(s['step'] == 'skipped-lines' for s in steps):
        return 0, 'the story does not show all lines'
    lines = {}
    for s in steps:
        if s['step'] == 'line':
            lines.setdefault(s['thread'], []).append([s['script']['function'], s['script']['line']])
            source = PROGRAMS[name].split('\n')[s['script']['line'] - 1].strip()
            if s['source'] != source:
                return 0, f"line {s['script']['line']} is {source!r}, not {s['source']!r}"
    found = [lines[thread] for thread in sorted(lines)]
    count = sum(map(len, found))
    if found == expected:
        return count, None
    report = [f'heisenbox: {found}', f'Python:    {expected}']
    return count, '\n'.join(report)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('names', nargs='*', metavar='NAME', help=f'one of {", ".join(PROGRAMS)}')
    parser.add_argument('--image', action='append', help='default: ' + ', '.join(IMAGES))
    options = parser.parse_args()
    cases = [(image, name) for image in options.image or IMAGES for name in options.names or PROGRAMS]
    failed = total = 0
    with concurrent.futures.ThreadPoolExecutor(max(1, min(8, (os.cpu_count() or 2) - 1))) as pool:
        for (image, name), (count, problem) in zip(cases, pool.map(lambda case: check(*case), cases)):
            print(f'{"FAIL" if problem else "ok  "} {image} {name}: {count} lines{chr(10) + problem if problem else ""}', flush=True)
            failed += problem is not None
            total += count
    print(f'python: {len(cases)} runs, {total} lines, {failed} runs differ')
    sys.exit(failed != 0)


if __name__ == '__main__':
    main()
