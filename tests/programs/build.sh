#!/bin/sh
# Builds the test programs with the compiler image that guest/Dockerfile makes. The result is
# kept in programs.tar, so that the tests need no compiler for riscv64:
#   docker run --rm -v "$PWD/tests/programs:/w" -w /w heisenbox-toolchain sh build.sh
set -eu
musl=/usr/lib/riscv64-linux-musl
mkdir -p /tmp/programs

# build NAME SOURCE OPTION...
build() {
  name=$1 source=$2
  shift 2
  riscv64-linux-gnu-gcc -g -O2 -static -nostdinc -isystem /usr/include/riscv64-linux-musl \
    -isystem "$(riscv64-linux-gnu-gcc -print-file-name=include)" -nostdlib -Wl,--build-id=none "$@" \
    -o "/tmp/programs/$name" $musl/crt1.o $musl/crti.o "$source" -L$musl -lc -lgcc -lgcc_eh $musl/crtn.o
}

for source in *.c; do build "${source%.c}" "$source"; done

# LLVM's linker leaves no space in the file between read-only data (here the build id) and code, so that both
# share a page of it, but not one of memory.
riscv64-linux-gnu-ld -z separate-code -static --verbose | sed '1,/^=====/d;/^=====/,$d' |
  sed '0,/ALIGN(CONSTANT (MAXPAGESIZE));/s//ALIGN(CONSTANT (MAXPAGESIZE)) + (. \& (CONSTANT (MAXPAGESIZE) - 1));/' > /tmp/packed.ld
build packed counter.c -Wl,--build-id=sha1,-z,separate-code,-T,/tmp/packed.ld
tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner -C /tmp/programs -cf programs.tar .
