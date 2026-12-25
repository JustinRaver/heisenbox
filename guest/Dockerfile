# Builds the guest: a Linux kernel for riscv64 with the hooks of heisenbox and its agent.
FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential gcc-riscv64-linux-gnu g++-riscv64-linux-gnu binutils-riscv64-linux-gnu \
    libc6-dev-riscv64-cross bc bison flex libssl-dev libelf-dev python3 xz-utils curl ca-certificates \
    cpio rsync kmod && rm -rf /var/lib/apt/lists/*
