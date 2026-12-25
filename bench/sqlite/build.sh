#!/bin/sh
# Usage: bench/sqlite/build.sh OUT
# Builds wal.c with SQLite 3.51.2, which has the WAL-reset bug (https://sqlite.org/wal.html#walresetbug),
# and with 3.51.3, where it is fixed. SQLite itself is not changed.
# The compiler image is made with: docker build -t heisenbox-toolchain guest
set -e
[ $# -eq 1 ] || { echo "usage: $0 OUT" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1" && cd "$1"

fetch() {
  [ -f "$1.zip" ] || curl -fsSL -o "$1.zip" "https://sqlite.org/2026/$1.zip"
  echo "$2  $1.zip" | shasum -a 256 -c -s || { echo "$1.zip is not the file it should be" >&2; exit 1; }
  unzip -qo "$1.zip"
}
fetch sqlite-amalgamation-3510200 6e2a845a493026bdbad0618b2b5a0cf48584faab47384480ed9f592d912f23ec
fetch sqlite-amalgamation-3510300 acb1e6f5d832484bf6d32b681e858c38add8b2acdfd42ac5df24b8afb46552b4

for version in 3510200 3510300; do
  docker run --rm --network none -v "$here:/test:ro" -v "$PWD:/out" -w /out heisenbox-toolchain \
    riscv64-linux-gnu-gcc -g -O1 -static -DSQLITE_OMIT_LOAD_EXTENSION -I sqlite-amalgamation-$version \
    -o wal-$version /test/wal.c sqlite-amalgamation-$version/sqlite3.c
done
