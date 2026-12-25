CC ?= cc
CFLAGS ?= -O2 -g
FLAGS = -std=c23 -D_GNU_SOURCE -ffp-contract=off -Wall -Wextra -Isrc
OBJECTS = $(patsubst src/%.c,build/%.o,$(wildcard src/*.c))
PARTS = $(filter-out build/main.o,$(OBJECTS))
TESTS = build/isa_test build/softfp_test build/map_test build/locks_test build/symbols_test build/repeat_test

heisenbox: $(OBJECTS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ -lm

build/%.o: src/%.c $(wildcard src/*.h) src/interp.inc Makefile | build
	$(CC) $(CFLAGS) $(FLAGS) -c -o $@ $<

build/%_test: tests/%_test.c $(PARTS)
	$(CC) $(CFLAGS) $(FLAGS) -o $@ $^ -lm

# Builds the Linux system for the box in a container. The volume keeps the kernel's sources.
guest: | build
	docker build -q -t heisenbox-toolchain guest
	docker run --rm -v "$(CURDIR)/guest:/guest:ro" -v "$(CURDIR)/build:/out" -v heisenbox-guest:/build heisenbox-toolchain sh /guest/build.sh

# heisenbox for browsers. Needs clang with its WebAssembly runtime, lld and wasi-libc.
WASM_CC ?= clang --target=wasm32-wasi
WASM_FLAGS = -O2 -mtail-call -mbulk-memory -msign-ext -mnontrapping-fptoint \
  -D_WASI_EMULATED_MMAN -Dmmap=web_mmap -Dmunmap=web_munmap
WASM_OBJECTS = $(patsubst src/%.c,build/web/%.o,$(wildcard src/*.c)) build/web/memory.o

web/heisenbox.wasm: $(WASM_OBJECTS)
	$(WASM_CC) $(WASM_FLAGS) -s -Wl,-z,stack-size=1048576 -o $@ $^

# The file system of the box in which the page compiles.
web/compiler/compiler.tar: web/compiler/build.sh web/compiler/compile.c web/compiler/config.h web/compiler/fetch.sh | build
	sh web/compiler/fetch.sh build/tinycc
	docker build -q -t heisenbox-toolchain guest
	docker run --rm --network none -v "$(CURDIR)/web/compiler:/w" -v "$(CURDIR)/build/tinycc:/tinycc:ro" heisenbox-toolchain sh /w/build.sh

page: web/heisenbox.wasm web/compiler/compiler.tar
	sh web/build.sh build/site

build/web/%.o: src/%.c $(wildcard src/*.h) src/interp.inc Makefile | build/web
	$(WASM_CC) $(WASM_FLAGS) $(FLAGS) -c -o $@ $<

build/web/memory.o: web/memory.c Makefile | build/web
	$(WASM_CC) $(WASM_FLAGS) $(FLAGS) -c -o $@ $<

build build/web:
	mkdir -p $@

test: heisenbox $(TESTS)
	build/isa_test tests/isa/riscv-tests.tar
	build/softfp_test
	build/map_test
	build/locks_test
	build/symbols_test tests/data
	build/repeat_test build/guest.img tests/programs/programs.tar
	python3 tests/box_test.py --state build/states.txt

clean:
	rm -rf build heisenbox

.PHONY: test guest page clean
