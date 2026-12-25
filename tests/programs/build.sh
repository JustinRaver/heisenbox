#!/bin/sh
# Builds the test programs with the compiler image that guest/Dockerfile makes. The result is
# kept in programs.tar, so that the tests need no compiler for riscv64:
#   docker run --rm -v "$PWD/tests/programs:/w" -w /w heisenbox-toolchain sh build.sh
set -eu
musl=/usr/lib/riscv64-linux-musl
mkdir -p /tmp/programs
for source in *.c; do
  riscv64-linux-gnu-gcc -g -O1 -static -nostdinc -isystem /usr/include/riscv64-linux-musl \
    -isystem "$(riscv64-linux-gnu-gcc -print-file-name=include)" -nostdlib -Wl,--build-id=none \
    -o "/tmp/programs/${source%.c}" $musl/crt1.o $musl/crti.o "$source" -L$musl -lc -lgcc -lgcc_eh $musl/crtn.o
done
tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner -C /tmp/programs -cf programs.tar .
