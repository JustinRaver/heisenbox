# The compilers for everything that runs in the box: the guest kernel with its agent, the test
# programs and the benchmark.
FROM debian:trixie-slim
RUN dpkg --add-architecture riscv64 && apt-get update && apt-get install -y --no-install-recommends \
    build-essential gcc-riscv64-linux-gnu g++-riscv64-linux-gnu binutils-riscv64-linux-gnu \
    libc6-dev-riscv64-cross musl-dev:riscv64 bc bison flex m4 libssl-dev libelf-dev python3 xz-utils \
    curl ca-certificates cpio rsync kmod qemu-user && rm -rf /var/lib/apt/lists/*
