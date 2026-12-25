#!/bin/sh
# Builds compiler.tar, the file system of the box in which the web page compiles, and licences.txt
# for what is in it. Runs in the container of guest/Dockerfile, with the source of TinyCC in /tinycc
# and this folder in /w.
set -eu
musl=/usr/lib/riscv64-linux-musl
headers="-nostdinc -isystem /usr/include/riscv64-linux-musl -isystem $(riscv64-linux-gnu-gcc -print-file-name=include)"
cc="riscv64-linux-gnu-gcc -Os -fno-asynchronous-unwind-tables $headers"
root=/tmp/root
mkdir -p $root/cc/include $root/cc/lib $root/tmp /tmp/runtime

$cc -w -static -nostdlib -DTCC_TARGET_RISCV64 -DONE_SOURCE=1 -I/w -I/tinycc -o $root/cc/compile \
  $musl/crt1.o $musl/crti.o /w/compile.c /tinycc/libtcc.c -L$musl -lc -lgcc $musl/crtn.o
riscv64-linux-gnu-strip $root/cc/compile

# What TinyCC wants to find in its library, together with the C library in one file.
cd /tmp/runtime
$cc -w -mno-relax -c /tinycc/lib/lib-arm64.c /tinycc/lib/stdatomic.c /tinycc/lib/atomic.S /tinycc/lib/builtin.c \
  /tinycc/lib/alloca.S /tinycc/lib/dsohandle.c
riscv64-linux-gnu-strip --strip-unneeded -R .comment -R .riscv.attributes -o $root/cc/lib/libc.a $musl/libc.a
riscv64-linux-gnu-strip --strip-unneeded ./*.o
riscv64-linux-gnu-ar qsD $root/cc/lib/libc.a ./*.o
riscv64-linux-gnu-ar rcsD $root/cc/lib/libtcc1.a dsohandle.o
for o in crt1.o crti.o crtn.o; do riscv64-linux-gnu-strip --strip-unneeded -o $root/cc/lib/$o $musl/$o; done

cp -r /usr/include/riscv64-linux-musl/. $root/cc/include
cp /tinycc/include/*.h $root/cc/include
{ cat /tinycc/COPYING; printf '\n\n'; cat /usr/share/doc/musl-dev/copyright; } > /w/licences.txt
tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner -C $root -cf /w/compiler.tar .
ls -la $root/cc $root/cc/lib /w/compiler.tar
gzip -9 -c /w/compiler.tar | wc -c
