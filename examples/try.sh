#!/bin/sh
# Usage: examples/try.sh OUT
# Builds all examples in OUT, in the way that the README describes, and looks for their failures.
# Needs zig, rustup, go and docker. HEISENBOX=<program> uses another one than that of this folder.
set -e
[ $# -eq 1 ] || { echo "usage: $0 OUT" >&2; exit 2; }
examples=$(cd "$(dirname "$0")" && pwd)
heisenbox=${HEISENBOX:-$examples/../heisenbox}
mkdir -p "$1" && cd "$1"

must_fail() {
  status=0
  printf '\n$ heisenbox test %s\n' "$*" | cut -c1-150 | head -3
  "$heisenbox" test "$@" || status=$?
  [ "$status" = 1 ] || { echo "no failure was found" >&2; exit 1; }
}

zig cc -target riscv64-linux-musl -static -g -O1 -UNDEBUG -o cache "$examples/../tests/programs/cache.c"
must_fail ./cache

zig c++ -target riscv64-linux-musl -static -g -O1 -std=c++20 -UNDEBUG -o queue "$examples/queue.cpp"
must_fail ./queue

rustup -q target add riscv64gc-unknown-linux-musl
rustc -g -O --target riscv64gc-unknown-linux-musl -C target-feature=+crt-static -C linker=rust-lld -o withdraw-rust "$examples/withdraw.rs"
must_fail ./withdraw-rust

GOOS=linux GOARCH=riscv64 go build -o withdraw-go "$examples/go/withdraw.go"
must_fail ./withdraw-go

must_fail --image python:3.14-alpine --setup 'python3 -c "import traceback"' --add "$examples/pool.py" python3 /box/pool.py

must_fail --image postgres:18-alpine --setup "$(cat "$examples/postgres/setup.sh")" --add "$examples/postgres/signup.sh" /box/signup.sh
