#!/bin/sh
# Builds riscv-tests.tar from the official tests. Runs in the container of guest/Dockerfile:
#   docker run --rm -v "$PWD":/isa heisenbox-guest sh /isa/build.sh
set -e
COMMIT=d11abcf43810c3f3abcb3e033d4b7de165cd07e7
mkdir -p /tmp/src /tmp/bin && cd /tmp/src
[ -d isa ] || curl -fsSL https://github.com/riscv-software-src/riscv-tests/archive/$COMMIT.tar.gz | tar xz --strip-components=1
cd isa
for test in rv64ui/*.S rv64um/*.S rv64ua/*.S rv64uf/*.S rv64ud/*.S rv64uc/*.S; do
  name=$(echo "${test%.S}" | tr / -)
  riscv64-linux-gnu-gcc -march=rv64gc -mabi=lp64d -static -mcmodel=medany -fvisibility=hidden -nostdlib -nostartfiles \
    -I/isa -Imacros/scalar -T/isa/link.ld "$test" -o /tmp/$name.elf
  riscv64-linux-gnu-objcopy -O binary /tmp/$name.elf /tmp/bin/$name
done
cp ../LICENSE /isa/LICENSE.riscv-tests
tar --format=ustar --sort=name --owner=0 --group=0 --numeric-owner --mtime=2026-01-01 -C /tmp/bin -cf /isa/riscv-tests.tar .
tar tf /isa/riscv-tests.tar | wc -l
