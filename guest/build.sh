#!/bin/sh
# Runs inside the container of the Dockerfile: /guest is this directory, /out takes the result,
# /build keeps sources and objects between runs.
set -e
V=$(cat /guest/kernel/version)
T=/build/linux-$V-heisenbox
mkdir -p /build/nolibc && cd /build
sh /guest/fetch.sh /build
if ! cmp -s /guest/kernel/edit.py $T/.heisenbox-edits; then
  rm -rf $T $T.new && mkdir $T.new && tar xf linux-$V.tar.xz -C $T.new --strip-components=1
  python3 /guest/kernel/edit.py $T.new && cp /guest/kernel/edit.py $T.new/.heisenbox-edits && mv $T.new $T
fi
cmp -s /guest/kernel/heisenbox.h $T/include/linux/heisenbox.h || cp /guest/kernel/heisenbox.h $T/include/linux/heisenbox.h
cmp -s /guest/kernel/heisenbox.c $T/kernel/heisenbox.c || cp /guest/kernel/heisenbox.c $T/kernel/heisenbox.c
cd $T
export ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu- 
export KBUILD_BUILD_TIMESTAMP='2026-01-01' KBUILD_BUILD_VERSION=1 KBUILD_BUILD_USER=heisenbox KBUILD_BUILD_HOST=heisenbox
make -s -C tools/include/nolibc headers_standalone OUTPUT=/build/nolibc/ >/dev/null
riscv64-linux-gnu-gcc -Os -Wall -Wextra -static -nostdlib -fno-stack-protector -fno-asynchronous-unwind-tables \
  -I/build/nolibc/sysroot/include -o /build/agent /guest/agent.c -lgcc
riscv64-linux-gnu-strip /build/agent
cat > /build/initramfs.list <<LIST
dir /dev 0755 0 0
nod /dev/console 0600 0 0 c 5 1
dir /.heisenbox 0755 0 0
file /.heisenbox/init /build/agent 0755 0 0
LIST
make -s tinyconfig
./scripts/kconfig/merge_config.sh -m .config /guest/kernel/fragment.config >/dev/null 2>&1
make -s olddefconfig
while read -r l; do case "$l" in
  CONFIG_*=n) ! grep -q "^${l%%=*}=[ym]" .config || echo "wanted off, is on: $l";;
  CONFIG_*) grep -qxF "$l" .config || echo "wanted, not set: $l";;
esac; done < /guest/kernel/fragment.config
make -s -j"$(nproc)" Image
cp arch/riscv/boot/Image /out/guest.img
cp System.map /out/guest.map
sha256sum /out/guest.img
