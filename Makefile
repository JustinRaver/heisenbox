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

build:
	mkdir -p build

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

.PHONY: test guest clean
