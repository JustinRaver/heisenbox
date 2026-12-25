#!/usr/bin/env python3
"""Checks whether the explanations are true.

This writes random programs with threads in which every value that is stored tells where it comes from: each writing
statement stores a number that no other statement stores. So the number shows which thread wrote it, on which line, and
to which variable, and every sentence of an explanation can be checked against the program: who read or wrote what, what
a run that passes reads instead and who had written that, who allocated and freed a block, on whose stack something lies,
and why there was no memory.

A program first runs in the default order and prints what it reads. In the test it gives up as soon as one of a few
chosen reads differs from that.

    python3 tests/truth.py --programs 200 --seed 1
"""
import argparse
import collections
import concurrent.futures
import json
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOL = os.environ.get("HEISENBOX", os.path.join(ROOT, "heisenbox"))

TYPES = [("unsigned char", 1, False), ("signed char", 1, True), ("unsigned short", 2, False), ("short", 2, True),
         ("unsigned", 4, True), ("int", 4, True), ("long", 8, True)]
CELLS = 6  # how many words of a block are used

PRELUDE = """\
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#define APART __attribute__((noinline))
static uint64_t expected[256][16];
static unsigned char known[256][16], reads[256];
static int recording, twin;
static void say(const char *format, ...) {
  char line[200];
  __builtin_va_list list;
  __builtin_va_start(list, format);
  int length = vsnprintf(line, sizeof line, format, list);
  __builtin_va_end(list);
  if (write(1, line, (size_t)length) != length) _exit(9);
}
static APART void see(int site, int line, uint64_t value, int fatal) {
  int n = reads[site]++;
  if (n >= 16) return;
  if (recording) say("R %d %d %llu\\n", site, n, (unsigned long long)value);
  if (recording || !fatal || !known[site][n] || expected[site][n] == value) return;
  say("DIFFERS line %d value %llu expected %llu twin %d\\n", line, (unsigned long long)value, (unsigned long long)expected[site][n], twin);
  if (fatal == 2) abort();
  _exit(1);
}
static void learn(char *text) {
  recording = !text;
  for (char *p = text ? strtok(text, ",") : NULL; p; p = strtok(NULL, ",")) {
    int site, n;
    unsigned long long value;
    if (sscanf(p, "%d:%d:%llu", &site, &n, &value) != 3) _exit(8);
    expected[site][n] = value;
    known[site][n] = 1;
  }
}
"""


class Program:
    def __init__(self, number, seed):
        self.random = random.Random(f"{seed}/{number}")
        self.name = f"p{number}"
        self.lines = PRELUDE.rstrip("\n").split("\n")
        self.writers = {}      # the number that is stored -> (role, line, place)
        self.allocations = {}  # size -> (role, line, slot)
        self.frees = collections.defaultdict(set)  # slot -> {(role, line)}
        self.resizes = collections.defaultdict(set)  # the same for realloc, which also copies what was in the block
        self.pages = {}        # line -> (reads or writes, offset)
        self.takers = set()    # (role, line) that take the pages away
        self.ranges = {}       # function -> (first line, last line)
        self.reads = []        # what kind of memory each of them reads
        self.libc = self.random.choice(["musl", "glibc"])
        self.optimize = self.random.choice(["-O0", "-O1", "-O1", "-O2", "-O3"])
        self.mode = self.random.choice(["plain"] * 4 + ["fork", "exec", "fork exec", "twins"])
        self.build()

    def put(self, text):
        self.lines.append(text)
        return len(self.lines)

    # ---- variables ----

    def build(self):
        r = self.random
        self.variables = {}  # name in C -> (name in the story, type, size, signed)
        fields = []
        for i in range(r.randint(2, 6)):
            kind, size, signed = r.choice(TYPES)
            fields.append(f"{kind} m{i};")
            self.variables[f"s.m{i}"] = (f"s.m{i}", kind, size, signed)
        self.put("static volatile struct { " + " ".join(fields) + " } s;")
        for i in range(r.randint(1, 5)):
            kind, size, signed = r.choice(TYPES)
            self.put(f"static volatile {kind} g{i};")
            self.variables[f"g{i}"] = (f"g{i}", kind, size, signed)
        self.atomics = [f"a{i}" for i in range(r.randint(0, 2))]
        for name in self.atomics:
            self.put(f"static _Atomic unsigned {name};")
        self.slots = [f"box{i}" for i in range(r.randint(0, 2))]
        for name in self.slots:
            self.put(f"static volatile unsigned *volatile {name};")
        self.has_pages = r.random() < 0.3
        self.put("static volatile unsigned *volatile pages;")
        self.pipes = 0
        self.put("static int pipes[32][2], sink[2];")
        self.put("static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;")
        self.put("static pthread_barrier_t gate[4];")
        # The same instruction for many variables.
        for kind, size, signed in TYPES:
            word = kind.replace(" ", "_")
            self.put(f"static APART {kind} get_{word}(volatile {kind} *p) {{ return *p; }}")
            self.put(f"static APART void set_{word}(volatile {kind} *p, {kind} v) {{ *p = v; }}")
        self.phases = []
        role = 1
        for phase in range(r.randint(1, 3)):
            count = r.randint(2, 4)
            self.phases.append(list(range(role, role + count)))
            role += count
        for phase, roles in enumerate(self.phases):
            self.locals = {n: f"local{n}" for n in roles if r.random() < 0.4}
            for name in self.locals.values():
                self.put(f"static volatile unsigned *volatile {name};")
            bodies = []
            for n in roles:
                bodies.append(n)
                self.write_role(n, phase, roles)
        self.write_main()

    def code(self, role, place):
        """A number for the next line, which writes to this place."""
        number = len(self.writers) + 1
        assert number < 256
        self.writers[number] = (role, len(self.lines) + 1, place)
        return number

    def value(self, number, size):
        if size == 1:
            return str(number)
        return f"({number} | n << 8)" if size == 2 else f"({number} | n << 8 | twin << 12)"

    # ---- statements ----

    def write_variable(self, role):
        name = self.random.choice(list(self.variables))
        story, kind, size, _ = self.variables[name]
        value = self.value(self.code(role, story), size)
        if self.random.random() < 0.3:
            self.put(f"    set_{kind.replace(' ', '_')}(&{name}, ({kind}){value});")
        else:
            self.put(f"    {name} = ({kind}){value};")

    def see(self, expression, size, kind):
        site = len(self.reads)
        self.reads.append(kind)
        mask = {1: "(unsigned char)", 2: "(unsigned short)", 4: "(unsigned)", 8: "(uint64_t)"}[size]
        return f"see({site}, __LINE__, {mask}({expression}), {self.random.choice([1, 1, 2])});"

    def read_variable(self, role):
        name = self.random.choice(list(self.variables))
        _, kind, size, _ = self.variables[name]
        what = f"get_{kind.replace(' ', '_')}(&{name})" if self.random.random() < 0.4 else name
        self.put("    " + self.see(what, size, "variable"))

    def use_atomic(self, role):
        if not self.atomics:
            return self.write_variable(role)
        name = self.random.choice(self.atomics)
        if self.random.random() < 0.5:
            self.put("    " + self.see(f"atomic_load(&{name})", 4, "atomic"))
        else:
            self.put(f"    atomic_exchange(&{name}, {self.value(self.code(role, name), 4)});")

    def use_lock(self, role):
        self.put("    pthread_mutex_lock(&lock);")
        for _ in range(self.random.randint(1, 3)):
            self.random.choice([self.write_variable, self.read_variable])(role)
        self.put("    pthread_mutex_unlock(&lock);")

    def new_size(self, role, slot):
        """No two lines allocate the same size."""
        large = self.random.random() < 0.2
        size = (200000 if large else 64) + 16 * len(self.allocations)
        self.allocations[size] = (role, len(self.lines) + 1, slot)
        return size

    def fill(self, role, slot, pointer):
        for cell in range(CELLS):
            self.put(f"      {pointer}[{cell}] = {self.value(self.code(role, (slot, cell * 4)), 4)};")

    def allocate(self, role):
        if not self.slots or len(self.writers) > 200:
            return self.write_variable(role)
        slot = self.random.choice(self.slots)
        self.put(f"    if (!{slot}) {{")
        size = self.new_size(role, slot)
        self.put(f"      volatile unsigned *p = malloc({size});" if self.random.random() < 0.5 else f"      volatile unsigned *p = calloc({size // 16}, 16);")
        if self.random.random() < 0.5:
            self.fill(role, slot, "p")
        self.put(f"      {slot} = p;")
        self.put("    }")

    def resize(self, role):
        if not self.slots:
            return self.read_variable(role)
        slot = self.random.choice(self.slots)
        self.put(f"    if ({slot}) {{")
        size = self.new_size(role, slot)
        line = self.put(f"      volatile unsigned *p = realloc((void *){slot}, {size});")
        self.frees[slot].add((role, line))
        self.resizes[slot].add((role, line))
        self.put(f"      {slot} = p;")
        self.put("    }")

    def release(self, role):
        if not self.slots:
            return self.read_variable(role)
        slot = self.random.choice(self.slots)
        self.put("    {")
        self.put(f"      volatile unsigned *p = {slot};")
        self.put(f"      {slot} = NULL;")
        line = self.put("      free((void *)p);")
        self.frees[slot].add((role, line))
        self.put("    }")

    def use_block(self, role):
        if not self.slots:
            return self.read_variable(role)
        slot, cell = self.random.choice(self.slots), self.random.randrange(CELLS)
        self.put("    {")
        self.put(f"      volatile unsigned *p = {slot};")
        if self.random.random() < 0.6:
            self.put("      if (p) " + self.see(f"p[{cell}]", 4, "block"))
        else:
            self.put(f"      if (p) p[{cell}] = {self.value(self.code(role, (slot, cell * 4)), 4)};")
        self.put("    }")

    def use_local(self, role):
        if not self.locals:
            return self.write_variable(role)
        owner = self.random.choice(list(self.locals))
        cell = self.random.randrange(4)
        self.put("    {")
        self.put(f"      volatile unsigned *p = {self.locals[owner]};")
        if self.random.random() < 0.5:
            self.put("      if (p) " + self.see(f"p[{cell}]", 4, "local"))
        else:
            self.put(f"      if (p) p[{cell}] = {self.value(self.code(role, ('local', owner, cell * 4)), 4)};")
        self.put("    }")

    def use_pages(self, role):
        if not self.has_pages:
            return self.read_variable(role)
        cell = self.random.randrange(4) * 1024 + self.random.randrange(8)
        line = len(self.lines) + 1
        if self.random.random() < 0.5:
            self.put("    " + self.see(f"pages[{cell}]", 4, "pages"))
            self.pages[line] = ("reads", cell * 4)
        else:
            self.put(f"    pages[{cell}] = {self.value(self.code(role, ('pages', cell * 4)), 4)};")
            self.pages[line] = ("writes", cell * 4)

    def take_pages(self, role):
        if not self.has_pages or self.takers:
            return self.read_variable(role)
        self.protects = self.random.random() < 0.4
        self.takers.add((role, len(self.lines) + 1))
        self.put("    mprotect((void *)pages, 16384, PROT_READ);" if self.protects else "    munmap((void *)pages, 16384);")

    def receive(self, role):
        """The kernel writes to the variable. The bytes are in the pipe from the start."""
        if self.pipes == 32:
            return self.read_variable(role)
        name = self.random.choice(list(self.variables))
        story, _, size, _ = self.variables[name]
        number = self.code(role, story)
        self.sent.append((self.pipes, number, size))
        self.put(f"    if (read(pipes[{self.pipes}][0], (void *)&{name}, {size}) < 0) _exit(7);")
        self.pipes += 1

    def send(self, role):
        name = self.random.choice(list(self.variables))
        self.put(f"    if (write(sink[1], (void *)&{name}, {self.variables[name][2]}) < 0) _exit(7);")

    def write_role(self, role, phase, roles):
        r = self.random
        self.sent = getattr(self, "sent", [])
        first = self.put(f"static void *role{role}(void *unused) {{")
        self.put("  (void)unused;")
        self.put("  unsigned n = 0;")
        if role in self.locals:
            self.put("  volatile unsigned own[4] = {0};")
            self.put(f"  {self.locals[role]} = own;")
        choices = [self.write_variable] * 6 + [self.read_variable] * 6 + [self.use_atomic] * 2 + [self.use_lock] * 2 + \
                  [self.allocate] * 2 + [self.resize, self.release] + [self.use_block] * 3 + [self.use_local] * 3 + \
                  [self.use_pages] * 2 + [self.take_pages, self.receive, self.receive, self.send]
        for _ in range(r.randint(1, 3)):
            repeated = r.random() < 0.3
            if repeated:
                self.put(f"  for (n = 0; n < {r.randint(2, 4)}; n++) {{")
            for _ in range(r.randint(1, 4)):
                if len(self.writers) < 235 and len(self.reads) < 250:
                    r.choice([c for c in choices if not (repeated and c in (self.receive, self.take_pages))])(role)
            if repeated:
                self.put("  }")
                self.put("  n = 0;")
        self.put(f"  pthread_barrier_wait(&gate[{phase}]);")
        self.put("  return NULL;")
        last = self.put("}")
        self.ranges[f"role{role}"] = (first, last)

    def write_main(self):
        first = self.put("int main(int argc, char **argv) {")
        self.put("  (void)argc;")
        if "exec" in self.mode:
            self.put('  if (!getenv("INNER")) {')
            if "fork" in self.mode:
                self.put("    int status;")
                self.put("    if (fork()) {")
                self.put("      wait(&status);")
                self.put("      if (WIFSIGNALED(status)) raise(WTERMSIG(status));")
                self.put("      return WEXITSTATUS(status);")
                self.put("    }")
            self.put('    memset(malloc(5000), 1, 5000);')
            self.put('    setenv("INNER", "1", 1);')
            self.put("    execv(argv[0], argv);")
            self.put("    return 6;")
            self.put("  }")
        self.put('  learn(getenv("EXPECTED"));')
        self.put("  if (pipe(sink)) return 5;")
        self.put(f"  for (int i = 0; i < {max(1, self.pipes)}; i++) if (pipe(pipes[i])) return 5;")
        if self.has_pages:
            self.put("  pages = mmap(NULL, 16384, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);")
        if self.mode in ("fork", "twins"):
            self.put("  int status, worst = 0;")
            self.put(f"  for (int i = 1; i <= {2 if self.mode == 'twins' else 1}; i++) {{")
            self.put("    if (!fork()) {")
            self.put(f"      twin = {'i' if self.mode == 'twins' else '0'};")
            self.put("      goto test;")
            self.put("    }")
            self.put("  }")
            self.put("  while (wait(&status) > 0) if (status && !worst) worst = status;")
            self.put("  if (WIFSIGNALED(worst)) raise(WTERMSIG(worst));")
            self.put("  return WEXITSTATUS(worst);")
            self.put("test:;")
        for pipe, number, size in self.sent:
            value = f"{number}" if size < 4 else f"{number} | twin << 12"
            self.put(f"  {{ uint64_t v = (uint64_t)({value}); if (write(pipes[{pipe}][1], &v, {size}) < 0) return 5; }}")
        self.put("  pthread_t t[16];")
        for phase, roles in enumerate(self.phases):
            self.put(f"  pthread_barrier_init(&gate[{phase}], NULL, {len(roles)});")
            for n in roles:
                self.put(f"  pthread_create(&t[{n}], NULL, role{n}, NULL);")
            for n in roles:
                self.put(f"  pthread_join(t[{n}], NULL);")
        self.put("  return 0;")
        last = self.put("}")
        self.ranges["main"] = (first, last)


# ---- checking ----

class Checker:
    def __init__(self, program, failure, output):
        self.p, self.f = program, failure
        self.wrong, self.claims = [], collections.Counter()
        self.threads = {t["thread"]: t for t in failure["threads"]}
        self.blocks = {b["name"]: b for b in failure["blocks"]}
        self.output = output

    def claim(self, kind, true, text):
        self.claims[kind] += 1
        if not true:
            self.wrong.append(f"{kind}: {text}")

    def role(self, thread):
        name = self.threads[thread]["name"]
        return int(name[4:]) if name.startswith("role") and name[4:].isdigit() else name

    def is_at(self, stack, role, line):
        function = f"role{role}" if isinstance(role, int) else role
        return any(f["function"] == function and f["line"] == line for f in stack)

    def slot_of_block(self, letter):
        block = self.blocks.get(letter)
        return self.p.allocations.get(block["size"], (None, None, None))[2] if block else None

    def place_of(self, step):
        """What the name of the memory means in the program. None if it is nothing that the program writes to."""
        memory = step["memory"]
        for story, kind, size, signed in self.p.variables.values():
            if memory == story and step["size"] == size:
                return story
        if memory in self.p.atomics:
            return memory
        if m := re.fullmatch(r"block ([A-Z])(?:\+(\d+))?", memory):
            return (self.slot_of_block(m[1]), int(m[2] or 0))
        if m := re.fullmatch(r"0x[0-9a-f]+ on (its own stack|the stack of thread (\d+))(, which has ended)?", memory):
            return ("local", self.role(step["thread"] if m[1] == "its own stack" else int(m[2])))
        return None

    def check_value(self, what, step, value, writer=None, stack=None):
        """The value was written to this memory by a line of the program, by this thread at this place if that is known."""
        place = self.place_of(step)
        text = f"{what} {value} in '{step['text']}'"
        if place is None or value == 0:
            return
        number = value & 0xff
        wrote = self.p.writers.get(number)
        in_block = isinstance(place, tuple) and place[0] != "local"
        if step["after_free"] or (in_block and (not wrote or wrote[2] != place)):
            # The allocator uses the memory in between, and realloc moves values. Then only the line can be checked.
            self.claims["not decidable"] += 1
            return
        if not wrote:
            if what == "old value" and not in_block and isinstance(place, tuple):
                self.claims["not decidable"] += 1  # what a library has left on the stack
                return
            return self.claim("value", False, f"{text}: nobody writes that")
        role, line, target = wrote
        if isinstance(place, tuple) and place[0] == "local":
            self.claim("stack", isinstance(target, tuple) and target[:2] == place, f"{text}: it is for {target}")
        else:
            self.claim("value", target == place, f"{text}: it is for {target}")
        if step["size"] >= 4 and self.p.mode == "twins":
            order = sorted({t["process"] for t in self.threads.values() if t["name"].startswith("role")})
            if len(order) == 2 and writer:
                self.claim("process", order.index(self.threads[writer]["process"]) + 1 == (value >> 12 & 3), f"{text}: it belongs to the other process")
        if writer:
            copied = in_block and any(self.role(writer) == r and self.is_at(stack, r, line) for r, line in self.p.resizes[place[0]])
            self.claim("writer", copied or (self.role(writer) == role and self.is_at(stack, role, line)), f"{text}: role{role} writes that at line {line}")

    def check_name(self, step):
        """Every access to the structure is one to a single member."""
        if re.match(r"s\b", step["memory"]):
            sizes = {story: size for story, _, size, _ in self.p.variables.values()}
            self.claim("member", sizes.get(step["memory"]) == step["size"], f"{step['size']} bytes in '{step['text']}'")

    def check_pointer(self, step, target, what):
        if step["memory"] not in self.p.slots or not target:
            return
        m = re.fullmatch(r"block ([A-Z])", target)
        self.claim("pointer", bool(m) and self.slot_of_block(m[1]) == step["memory"], f"{what} {target} in '{step['text']}'")

    def check_text(self, step):
        """The numbers in the sentence are those of the value, with a sign if the variable has one."""
        for story, kind, size, signed in self.p.variables.values():
            if step["memory"] != story or step["size"] != size:
                continue
            value = step["value"]
            if signed and value >> (8 * size - 1):
                value -= 1 << 8 * size
            shown = re.search(r" = (-?\d+|0x[0-9a-f]+)", step["text"])
            by_kernel = step.get("by_kernel") or any((f["function"] or "").startswith("set_") for f in step["stack"][:1])
            number = shown and int(shown[1], 0)
            if step["access"] == "read" and not by_kernel:
                self.claim("sign", number == value or number == step["value"] and size >= 4, f"'{step['text']}' should be {value}")

    def check_step(self, step):
        thread, role = step["thread"], self.role(step["thread"])
        own = [f for f in step.get("stack", []) if f["function"] in self.p.ranges]
        for f in own:
            first, last = self.p.ranges[f["function"]]
            self.claim("line", first <= f["line"] <= last, f"{f['function']} has no line {f['line']}")
        if own and isinstance(role, int):
            self.claim("function", own[-1]["function"] == f"role{role}", f"{step['text']} at {step['place']} by role{role}")
        if step["step"] == "system-call" and re.match(r"munmap|mprotect", step["text"]) and "16384" in step["text"]:
            self.claim("taker", any(self.is_at(step["stack"], r, line) for r, line in self.p.takers), f"{step['text']} at {step['place']}")
        if step["step"] != "access":
            return
        self.check_text(step)
        self.check_name(step)
        if step["access"] in ("write", "atomic"):
            self.check_value("value", step, step["value"], thread, step["stack"])
            self.check_value("old value", step, step["old"])
        else:
            self.check_value("value", step, step["value"])
        self.check_pointer(step, step.get("points_to"), "points to")
        self.check_pointer(step, step.get("old_pointed_to"), "pointed to")
        if "expected" in step:
            e = step["expected"]
            self.check_value("expected value", step, e["value"], e["written_by"] or None, e["stack"])
            self.claim("difference", e["value"] != step["value"] or "points_to" in step, f"'{step['text']}' does not differ")
            if "block" in e:
                slot = (self.check_block(e["block"]) or (None, None, None))[2]
                self.claim("pointer", slot in (None, step["memory"]) or step["memory"] not in self.p.slots, f"'{step['text']}' should point to a block of {slot}")
            if e["value"] == 0 and self.place_of(step) and not isinstance(self.place_of(step), tuple):
                self.claim("nobody", not e["stack"], f"'{step['text']}' should read 0, which nobody writes")

    def check_difference(self):
        """The program itself has said which value made it give up."""
        said = re.findall(r"^DIFFERS line (\d+) value (\d+) expected (\d+) twin \d+$", self.output, re.MULTILINE)
        if len(said) != 1:
            return
        line, value, expected = map(int, said[0])
        steps = [s for s in self.f["steps"] if "expected" in s]
        self.claims["programs that gave up"] += 1
        for s in steps:
            in_line = any(f["line"] == line and f["function"] in self.p.ranges for f in s["stack"])
            if not in_line or "points_to" in s or "block" in s["expected"]:  # it had no counterpart, or the pointer to it was wrong
                self.claims["another read shown"] += 1
                continue
            self.claims["the decisive read shown"] += 1
            self.claim("read", s["value"] == value, f"'{s['text']}', but the program has seen {value}")
            if not isinstance(self.place_of(s), tuple):
                self.claim("expected", s["expected"]["value"] == expected, f"'{s['text']}' should be {s['expected']['value']}, but the program expects {expected}")

    def check_block(self, b):
        made = self.p.allocations.get(b["size"])
        if made and b["allocated_by"]:
            role, line, _ = made
            self.claim("allocated", self.role(b["allocated_by"]) == role and self.is_at(b["stack"], role, line),
                       f"block of {b['size']} bytes at {b['place']} by {self.role(b['allocated_by'])}, not role{role} line {line}")
        return made

    def check_blocks(self):
        for b in self.f["blocks"]:
            made = self.check_block(b)
            if made and "freed_by" in b:
                slot = made[2]
                who = self.role(b["freed_by"])
                self.claim("freed", any(r == who and self.is_at(b["freed_stack"], r, line) for r, line in self.p.frees[slot]),
                           f"block of {b['size']} bytes freed at {b['freed_place']} by {who}")

    def check_fault(self):
        for t in self.f["threads"]:
            m = re.search(r"SIG(?:SEGV|BUS): (?:its stack is full: )?it (reads|writes) (0x[0-9a-f]+|block [A-Z](?:\+\d+)?)(.*)", t.get("text", ""))
            if not m:
                continue
            place = next((f for f in t["stack"] if f["function"] in self.p.ranges), None)
            kind, offset = self.p.pages.get(place["line"], (None, None)) if place else (None, None)
            if not kind:
                continue
            self.claim("fault", m[1] == kind and m[2].startswith("0x") and int(m[2], 16) % 16384 % 4096 == offset % 4096, t["text"])
            ending = "where that is not allowed" if self.p.protects else "which is not there any more"
            self.claim("reason", ending in m[3], t["text"])
            self.claim("taker told", any(s["step"] == "system-call" and re.match(r"munmap|mprotect", s["text"]) for s in self.f["steps"]), "nobody has taken the pages away")

    def check(self):
        for step in self.f["steps"]:
            self.check_step(step)
        self.check_blocks()
        self.check_difference()
        self.check_fault()
        return self


# ---- running ----

def compile_all(programs, folder, zig):
    for p in programs:
        with open(os.path.join(folder, p.name + ".c"), "w") as f:
            f.write("\n".join(p.lines) + "\n")
    musl = "/usr/lib/riscv64-linux-musl"
    commands = []
    for p in programs:
        common = f"riscv64-linux-gnu-gcc -std=gnu23 -g {p.optimize} -w -static"
        if zig:
            commands.append(f"{zig} cc -target riscv64-linux-musl -std=gnu23 -g {p.optimize} -w -static -o {p.name} {p.name}.c")
        elif p.libc == "musl":
            commands.append(f'{common} -nostdinc -isystem /usr/include/riscv64-linux-musl -isystem "$(riscv64-linux-gnu-gcc -print-file-name=include)" '
                            f"-nostdlib -o {p.name} {musl}/crt1.o {musl}/crti.o {p.name}.c -L{musl} -lc -lgcc -lgcc_eh {musl}/crtn.o")
        else:
            commands.append(f"{common} -pthread -o {p.name} {p.name}.c")
    with open(os.path.join(folder, "build.txt"), "w") as f:
        f.write("\n".join(commands) + "\n")
    build = "tr '\\n' '\\0' < build.txt | xargs -0 -P 8 -n 1 sh -c"
    if zig or shutil.which("riscv64-linux-gnu-gcc"):
        subprocess.run(["sh", "-c", build], cwd=folder, check=True)
    else:
        subprocess.run(["docker", "run", "--rm", "--network", "none", "-v", f"{folder}:/w", "-w", "/w", "heisenbox-toolchain", "sh", "-c", build], check=True)


def try_program(p, folder, options):
    path = os.path.join(folder, p.name)
    result = {"name": p.name, "claims": collections.Counter(), "wrong": [], "stories": 0, "about": f"{p.libc} {p.optimize} {p.mode}"}
    record = subprocess.run([TOOL, "run", path], check=False, capture_output=True, text=True)
    if record.returncode:
        result["claims"]["fails in the default order"] += 1
        return result
    values = collections.defaultdict(set)
    for site, n, value in re.findall(r"^R (\d+) (\d+) (\d+)$", record.stdout, re.MULTILINE):
        values[int(site), int(n)].add(value)
    known = {key: next(iter(v)) for key, v in values.items() if len(v) == 1}  # twins can read different things
    for seed in range(1, options.seeds + 1):
        search(p, path, seed, known, options, result)
    return result


def search(p, path, seed, known, options, result):
    chance = random.Random(f"{p.name}/{seed}")
    sites = sorted({site for site, n in known})
    likely = [site for site in sites for _ in range({"block": 6, "local": 6, "pages": 2}.get(p.reads[site], 1))]
    chosen = {chance.choice(likely) for _ in range(chance.randint(1, 3))} if likely else set()
    expected = ",".join(f"{site}:{n}:{value}" for (site, n), value in known.items() if site in chosen)
    world = f"{path}.{seed}.world"
    run = subprocess.run([TOOL, "test", "--json", "--workers", "1", "--seed", str(seed), "--schedules", str(options.schedules),
                          "--save", world, "--env", f"EXPECTED={expected}", path], check=False, capture_output=True)
    try:
        found = json.loads(run.stdout)
    except ValueError:
        result["wrong"].append(f"no JSON, exit code {run.returncode}: {run.stderr.decode(errors='replace')[-300:]}")
        return
    if not found["found"]:
        return
    result["stories"] += 1
    checker = Checker(p, found["failure"], found["failure"]["output"]).check()
    result["claims"] += checker.claims
    result["wrong"] += [f"seed {seed}: {w}" for w in checker.wrong]
    if not checker.wrong and os.path.exists(world) and not options.keep:
        os.remove(world)


def main():
    parser = argparse.ArgumentParser(description="Checks whether the explanations of random programs are true.")
    parser.add_argument("--programs", type=int, default=60)
    parser.add_argument("--first", type=int, default=0, help="number of the first program")
    parser.add_argument("--seed", default="1", help="another sequence of programs")
    parser.add_argument("--seeds", type=int, default=2, help="how many failures to look for in each program")
    parser.add_argument("--schedules", type=int, default=2000)
    parser.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) // 2))
    parser.add_argument("--zig", help="compile with this zig, for example 'python3 -m ziglang', and not with GCC")
    parser.add_argument("--folder", help="keep the programs here")
    parser.add_argument("--keep", action="store_true", help="and all failures")
    options = parser.parse_args()
    folder = os.path.abspath(options.folder or tempfile.mkdtemp(prefix="heisenbox-truth-"))
    os.makedirs(folder, exist_ok=True)
    programs = [Program(i, options.seed) for i in range(options.first, options.first + options.programs)]
    compile_all(programs, folder, options.zig)
    claims, wrong, stories = collections.Counter(), 0, 0
    with concurrent.futures.ThreadPoolExecutor(options.jobs) as pool:
        for result in pool.map(lambda p: try_program(p, folder, options), programs):
            claims += result["claims"]
            wrong += len(result["wrong"])
            stories += result["stories"]
            for w in result["wrong"]:
                print(f"{result['name']} ({result['about']}) {w}")
    about = {k: claims.pop(k) for k in ("fails in the default order", "not decidable", "programs that gave up", "the decisive read shown", "another read shown") if k in claims}
    print(f"truth: {stories} explanations of {len(programs)} programs, {sum(claims.values())} statements, {wrong} wrong")
    print("  " + ", ".join(f"{v} {k}" for k, v in sorted(claims.items(), key=lambda x: -x[1])))
    print("  " + ", ".join(f"{k}: {v}" for k, v in about.items()))
    if not options.folder and not wrong:
        shutil.rmtree(folder)
    elif wrong:
        print(f"  The programs are in {folder}.")
    sys.exit(1 if wrong or not stories else 0)


if __name__ == "__main__":
    main()
