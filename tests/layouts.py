#!/usr/bin/env python3
"""Checks the names of members and elements, such as `queue.items[2].id`.

This writes C and C++ files with random types: structures, unions, arrays, bit-fields and base classes in each other,
packed, aligned or neither. The compiler writes down where it has put each member. From that the test works out what any
bytes of a variable are called, and compares it with the name that a story would show.

    make build/layouts_test && python3 tests/layouts.py --programs 40 --seed 1
"""
import argparse
import collections
import concurrent.futures
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
from dataclasses import dataclass, field

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
READER = os.path.join(ROOT, "build", "layouts_test")

# The @ stands for the name.
SCALARS = ["char @", "signed char @", "unsigned short @", "short @", "int @", "unsigned @", "long @", "unsigned long @",
           "float @", "double @", "long double @", "__int128 @", "void *@", "const char *@", "int (*@)(int)",
           "short (*@)[3]", "enum color @"]
COMMON_NAMES = ["count", "size", "next"]  # several types have members with these


@dataclass
class Scalar:
    text: str


@dataclass
class Array:
    element: object
    counts: list


@dataclass
class Alias:
    name: str
    target: object


@dataclass
class Member:
    kind: object
    name: str = ""  # empty for a structure or a union without a name, and for bits that only fill a gap
    bits: int | None = None
    before: str = ""
    behind: str = ""


@dataclass
class Record:
    keyword: str
    name: str
    members: list
    bases: list = field(default_factory=list)  # pairs of (type, is it virtual)
    behind: str = ""
    methods: str = ""
    places: list = field(default_factory=list)
    names: collections.Counter = field(default_factory=collections.Counter)  # of all members, also of all base classes


@dataclass
class Place:
    """Where the compiler has put a member of a structure, one of a base class or of a part without a name."""
    member: Member
    readable: bool  # not in a union without a name
    origin: object = None  # its place in the base class
    beside: object = None  # another place that comes from the same base class, and that offsetof() knows
    start: int = 0
    size: int = 0

    def is_simple(self):
        return self.member.bits is None and self.member.name not in COMMON_NAMES


def plain(kind):
    while isinstance(kind, Alias):
        kind = kind.target
    return kind


def is_trivial(kind):
    """Whether it can be in a union of C++."""
    kind = plain(kind)
    if isinstance(kind, Array):
        return is_trivial(kind.element)
    if isinstance(kind, Scalar):
        return True
    return not kind.methods and all(is_trivial(b) and not virtual for b, virtual in kind.bases) and all(is_trivial(m.kind) for m in kind.members)


def declare(kind, name):
    if isinstance(kind, Array):
        return declare(kind.element, name + "".join(f"[{n}]" for n in kind.counts))
    if isinstance(kind, Scalar):
        return kind.text.replace("@", name)
    return f"{kind.name} {name}"


def body(record):
    lines = []
    for m in record.members:
        if m.bits is not None:
            lines.append(f"  {declare(m.kind, m.name)} : {m.bits};")
        elif m.name:
            lines.append(f"  {m.before}{declare(m.kind, m.name)}{m.behind};")
        else:
            lines.append(f"  {m.kind.keyword} {body(m.kind)};")
    return "{\n" + "\n".join(lines) + f"\n{record.methods}}}{record.behind}"


class File:
    """A file with random types and variables, and what the compiler has to write down about them."""

    def __init__(self, number, seed):
        self.random = random.Random(f"{seed}/{number}")
        self.cpp = self.random.random() < 0.4
        self.name = f"l{number}.{'cpp' if self.cpp else 'c'}"
        self.options = self.random.choice(["-O0", "-O1", "-O2"]) + f" -gdwarf-{self.random.choice([2, 3, 4, 5, 5])}"
        self.count = 0
        self.taken = set()  # the common names in the type that is made now
        self.records, self.others, self.variables = [], [], []
        self.lines = ["enum color { RED, GREEN };", "#define PLACE(type, member) __builtin_offsetof(type, member), sizeof(((type *)0)->member)"]
        self.facts, self.probes = [], []
        for _ in range(self.random.randint(6, 14)):
            self.add_type()
        for _ in range(self.random.randint(10, 30)):
            self.add_variable()
        self.write_facts()

    def new_name(self, prefix):
        self.count += 1
        return f"{prefix}{self.count}"

    def member_name(self):
        free = [name for name in COMMON_NAMES if name not in self.taken]
        if free and self.random.random() < 0.2:
            self.taken.add(free[0])
            return free[0]
        return self.new_name(self.random.choice(["__m", "_M"]) if self.random.random() < 0.04 else "m")

    # ---- types ----

    def scalar(self):
        text = self.random.choice(SCALARS)
        if not self.cpp and text == "int @" and self.random.random() < 0.2:
            text = "_Atomic int @"
        return Scalar(text)

    def kind(self, trivial=False):
        r = self.random
        known = [k for k in self.records + self.others if not trivial or is_trivial(k)]
        kind = r.choice(known) if known and r.random() < 0.45 else self.scalar()
        if r.random() < 0.35:
            kind = Array(kind, [r.choice([1, 2, 2, 3, 3, 4, 5, 7]) for _ in range(r.choice([1, 1, 1, 2, 2, 3]))])
        return kind

    def member(self, trivial):
        r = self.random
        before = r.choice(["const ", "volatile "]) if r.random() < 0.15 else ""
        behind = f" __attribute__((aligned({r.choice([2, 4, 8, 16, 32])})))" if r.random() < 0.08 else ""
        return Member(self.kind(trivial), self.member_name(), None, "" if self.cpp else before, behind)

    def members(self, most, nested, bits, trivial=False):
        r, members = self.random, []
        for _ in range(r.randint(1, most)):
            chance = r.random()
            if bits and chance < 0.15:
                for _ in range(r.randint(1, 4)):
                    text, width = r.choice([("unsigned char @", 8), ("unsigned short @", 16), ("unsigned @", 32), ("unsigned long @", 64)])
                    named = r.random() < 0.85
                    members.append(Member(Scalar(text), self.member_name() if named else "", r.randint(1 if named else 0, width)))
            elif nested and chance < 0.28:
                keyword = r.choice(["struct", "union"])
                bits_inside = bits and not self.cpp and keyword == "struct"
                members.append(Member(Record(keyword, "", self.members(3, chance < 0.18, bits_inside, self.cpp))))
            else:
                members.append(self.member(trivial))
        if not any(m.name and m.bits is None and m.name not in COMMON_NAMES for m in members):
            members.append(Member(self.kind(trivial), self.new_name("m")))
        return members

    def add_type(self):
        r = self.random
        self.taken = set()
        chance = r.random()
        if chance < 0.15:
            alias = Alias(self.new_name("t"), self.kind())
            self.lines.append(f"typedef {declare(alias.target, alias.name)};")
            self.others.append(alias)
            return
        name = self.new_name("s")
        behind = r.choice([" __attribute__((packed))", " __attribute__((packed, aligned(2)))", " __attribute__((aligned(16)))"]) if r.random() < 0.2 else ""
        if chance < 0.27:
            union = Record("union", f"union {name}", self.members(4, True, False, self.cpp), behind=behind)
            self.lines.append(f"{union.name} {body(union)};")
            self.others.append(union)
            return
        bases = []
        if self.cpp and self.records and r.random() < 0.5:
            bases = [(base, r.random() < 0.1) for base in r.sample(self.records, min(len(self.records), r.choice([1, 1, 2])))]
            if {id(b) for b, _ in bases} & {id(b) for base, _ in bases for b in self.ancestors(base)}:
                bases = bases[:1]  # the same names twice would be ambiguous
            if len({id(b) for base, _ in bases for b in (base, *self.ancestors(base))}) < sum(1 + len(self.ancestors(base)) for base, _ in bases):
                bases = bases[:1]
        methods = f"  virtual int {self.new_name('f')}() const {{ return 1; }}\n" if self.cpp and r.random() < 0.2 else ""
        # Only what the compiler can fill in without a constructor shows where bit-fields are.
        bits = not self.cpp or (not bases and not methods and r.random() < 0.5)
        record = Record("struct", f"struct {name}", self.members(7, True, bits, self.cpp and bits), bases, behind, methods)
        inherits = " : " + ", ".join(("virtual " if virtual else "") + base.name.split()[-1] for base, virtual in bases) if bases else ""
        if not bases and not record.methods and r.random() < 0.3:
            record.name = name
            self.lines.append(f"typedef struct {body(record)} {name};")
        else:
            attributes, record.behind = record.behind, ""
            self.lines.append(f"struct{attributes} {name}{inherits} {body(record)};")
        self.find_places(record)
        self.records.append(record)

    def ancestors(self, record):
        return [b for base, _ in record.bases for b in (base, *self.ancestors(base))]

    # ---- what the compiler tells ----

    def find_places(self, record):
        def add(members, readable):
            for m in members:
                if m.name:
                    record.places.append(Place(m, readable))
                    record.names[m.name] += 1
                elif m.bits is None:
                    add(m.kind.members, readable and m.kind.keyword == "struct")

        for base, virtual in record.bases:
            inherited = [Place(p.member, p.readable, p) for p in base.places if not virtual]
            for place in inherited:
                place.beside = next(p for p in inherited if p.is_simple())
            record.places += inherited
            record.names += base.names
        add(record.members, True)

    def write_facts(self):
        for record in self.records:
            for place in record.places:
                m = place.member
                if place.origin and not place.is_simple():
                    continue
                if m.bits is None:
                    self.facts.append((place, f"PLACE({record.name}, {m.name})"))
                else:
                    probe = f"probe{len(self.probes)}"
                    self.probes.append((place, probe))
                    self.lines.append(f"extern const {record.name} {probe};")
                    self.lines.append(f"const {record.name} {probe} = {{.{m.name} = {(1 << m.bits) - 1}ul}};")
        exported = 'extern "C" ' if self.cpp else "extern "
        self.lines.append(f"{exported}const unsigned long facts[];")
        self.lines.append("const unsigned long facts[] = {")
        self.lines += [f"  {text}," for _, text in self.facts]
        self.lines += [f"  sizeof({v.path})," for v in self.variables] + ["  0", "};"]
        self.lines.append(f"{exported}const void *const addresses[];")
        self.lines.append("const void *const addresses[] = {" + ", ".join(f"(const void *)&{v.path}" for v in self.variables) + "};")
        # The program never runs. Constructors want to have a memset.
        prefix = 'extern "C" ' if self.cpp else ""
        self.lines.append(f"{prefix}void *memset(void *p, int, unsigned long) {{ return p; }}")
        self.lines.append(f"{prefix}void _start(void) {{ for (;;) __asm__ volatile(\"\" : : \"r\"(facts), \"r\"(addresses)); }}")

    def add_variable(self):
        r = self.random
        kind = r.choice(self.records) if self.records and r.random() < 0.6 else self.kind()
        if r.random() < 0.3:
            kind = Array(kind, [r.randint(1, 4) for _ in range(r.randint(1, 2))])
        name, space = self.new_name("v"), "shop" if self.cpp and r.random() < 0.3 else ""
        text = f"{r.choice(['', '', 'static ', 'volatile '])}{declare(kind, name)};"
        if self.cpp:
            text = text.replace("volatile ", "", 1)
        self.lines.append(f"namespace {space} {{ {text} }}" if space else text)
        self.variables.append(Variable(f"{space}::{name}" if space else name, kind))

    def learn(self, elf):
        """Takes over what the compiler has written down."""
        numbers = iter(elf.words("facts"))
        for place, _ in self.facts:
            place.start, place.size = next(numbers), next(numbers)
        for v in self.variables:
            v.size = next(numbers)
        for v, address in zip(self.variables, elf.words("addresses"), strict=True):
            v.address = address
        for place, probe in self.probes:
            used = [i for i, byte in enumerate(elf.bytes_of(probe)) if byte]
            place.start, place.size = used[0], used[-1] + 1 - used[0]
        for place in (p for record in self.records for p in record.places if p.origin and not p.is_simple()):
            place.start = place.origin.start + place.beside.start - place.beside.origin.start
            place.size = place.origin.size


@dataclass
class Variable:
    path: str
    kind: object
    address: int = 0
    size: int = 0

    def way(self, offset, size, pointer):
        """The parts that have these bytes, from the variable down: (name, start, size)."""
        kind, start, whole = plain(self.kind), 0, self.size
        parts = [(self.path, 0, self.size)]
        while not (pointer and offset == start):
            if isinstance(kind, Array):
                each = whole // kind.counts[0]
                index = (offset - start) // each if each else 0
                if not each or index >= kind.counts[0] or offset + size > start + (index + 1) * each:
                    break
                text, start, whole = f"[{index}]", start + index * each, each
                kind = plain(Array(kind.element, kind.counts[1:]) if kind.counts[1:] else kind.element)
            elif isinstance(kind, Record) and kind.keyword == "struct":
                met = [p for p in kind.places if start + p.start < offset + size and offset < start + p.start + p.size]
                if len(met) != 1 or not met[0].readable or met[0].member.bits is not None or met[0].member.name.startswith("_"):
                    break
                place = met[0]
                if offset < start + place.start or offset + size > start + place.start + place.size:
                    break
                # In C++ such a name means the member of the class that inherits, or nothing at all.
                if place.origin and kind.names[place.member.name] > 1:
                    break
                text, start, whole = f".{place.member.name}", start + place.start, place.size
                kind = plain(place.member.kind)
            else:
                break
            parts.append((parts[-1][0] + text, start, whole))
        return parts

    def name(self, offset, size):
        path, start, _ = self.way(offset, size or 1, not size)[-1]
        return path + (f"+{offset - start}" if offset > start else "")


class Elf:
    def __init__(self, path):
        with open(path, "rb") as f:
            self.data = f.read()
        table, (size, count) = struct.unpack_from("<Q", self.data, 40)[0], struct.unpack_from("<HH", self.data, 58)
        self.sections = [struct.unpack_from("<IIQQQQIIQQ", self.data, table + i * size) for i in range(count)]
        self.symbols = {}
        for _, kind, _, _, offset, length, link, _, _, _ in self.sections:
            for at in range(offset, offset + length, 24) if kind == 2 else ():
                name, _, _, section, address, bytes_ = struct.unpack_from("<IBBHQQ", self.data, at)
                if section and section < count:
                    start = self.sections[link][4] + name
                    text = self.data[start:self.data.index(b"\0", start)].decode()
                    self.symbols[text] = (address, bytes_, self.sections[section])

    def bytes_of(self, name):
        address, size, section = self.symbols[name]
        start = section[4] + address - section[3]
        return self.data[start:start + size]

    def words(self, name):
        data = self.bytes_of(name)
        return struct.unpack(f"<{len(data) // 8}Q", data)


def build(files, folder, zig):
    commands = []
    for f in files:
        with open(os.path.join(folder, f.name), "w") as out:
            out.write("\n".join(f.lines) + "\n")
        standard = "-std=gnu++20 -fno-exceptions -fno-rtti" if f.cpp else "-std=gnu23"
        compiler = f"{zig} {'c++' if f.cpp else 'cc'} -target riscv64-linux-musl -fno-sanitize=all" if zig else f"riscv64-linux-gnu-{'g++' if f.cpp else 'gcc'}"
        commands.append(f"{compiler} {standard} {f.options} -w -nostdlib -static -o {f.name}.elf {f.name}")
    with open(os.path.join(folder, "build.txt"), "w") as out:
        out.write("\n".join(commands) + "\n")
    run = "tr '\\n' '\\0' < build.txt | xargs -0 -P 4 -n 1 sh -c"
    if zig or shutil.which("riscv64-linux-gnu-gcc"):
        subprocess.run(["sh", "-c", run], cwd=folder, check=True)
    else:
        subprocess.run(["docker", "run", "--rm", "--network", "none", "-v", f"{folder}:/w", "-w", "/w", "heisenbox-toolchain", "sh", "-c", run], check=True)


def ask(f, folder, seed):
    """Compares the names of random bytes. Returns the number of them by kind, and what is wrong."""
    path = os.path.join(folder, f.name + ".elf")
    f.learn(Elf(path))
    r, questions = random.Random(f"{seed}/{f.name}/questions"), []
    for v in f.variables:
        for _ in range(60 if v.size else 0):
            at = r.randrange(v.size)
            if r.random() < 0.5:
                _, at, size = r.choice(v.way(at, 1, False))
            else:
                size = min(r.choice([1, 2, 4, 8, 16]), v.size - at)
            questions.append((v, at, 0 if r.random() < 0.2 else size))
    lines = "".join(f"{v.address + at} {size}\n" for v, at, size in questions)
    answers = subprocess.run([READER, path], input=lines, capture_output=True, text=True, check=True).stdout.splitlines()
    kinds, wrong = collections.Counter(), []
    for (v, at, size), answer in zip(questions, answers, strict=True):
        expected = v.name(at, size)
        kinds["with an offset" if "+" in expected else "a member" if "." in expected else "an element" if "[" in expected else "a variable"] += 1
        if answer != expected:
            wrong.append(f"{f.name} ({f.options}): {size or 'pointer to'} bytes at {at} of {v.path} are '{expected}', not '{answer}'")
    return kinds, wrong


def main():
    parser = argparse.ArgumentParser(description="Checks the names of members and elements with random types.")
    parser.add_argument("--programs", type=int, default=40)
    parser.add_argument("--seed", default="1")
    parser.add_argument("--zig", help="compile with this zig, for example 'python3 -m ziglang', and not with GCC")
    parser.add_argument("--folder", help="keep the files here")
    options = parser.parse_args()
    folder = os.path.abspath(options.folder or tempfile.mkdtemp(prefix="heisenbox-layouts-"))
    os.makedirs(folder, exist_ok=True)
    files = [File(i, options.seed) for i in range(options.programs)]
    build(files, folder, options.zig)
    kinds, wrong = collections.Counter(), []
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        for counted, failed in pool.map(lambda f: ask(f, folder, options.seed), files):
            kinds += counted
            wrong += failed
    for w in wrong[:40]:
        print(w)
    print(f"layouts: {sum(kinds.values())} names in {len(files)} programs, {len(wrong)} wrong")
    print("  " + ", ".join(f"{count} {kind}" for kind, count in kinds.most_common()))
    if wrong:
        print(f"  The programs are in {folder}.")
    elif not options.folder:
        shutil.rmtree(folder)
    sys.exit(1 if wrong or not kinds else 0)


if __name__ == "__main__":
    main()
