#!/bin/sh
# Usage: bench/often.sh [RUNS]
# Counts how often the example of the README and those of the page fail when they simply run on this computer. They
# are built without optimization, like on the page.
set -e
runs=${1:-100000}
root=$(cd "$(dirname "$0")/.." && pwd)
folder=$(mktemp -d)
trap 'rm -rf "$folder"' EXIT
cc -O2 -o "$folder/often" "$root/bench/often.c"
for source in tests/programs/cache.c web/examples/cache.c web/examples/stack.c web/examples/transfer.c \
  web/examples/queue.c web/examples/answer.c web/examples/once.c; do
  cc -g -pthread -o "$folder/program" "$root/$source"
  printf '%s: ' "$source"
  "$folder/often" "$runs" "$folder/program"
done
