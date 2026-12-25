#!/usr/bin/env bash
# Usage: bench/sctbench/build.sh OUT
# Builds the SCTBench programs as static riscv64 Linux executables into OUT/<suite>/<name>/.
# SCTBENCH_SRC=<existing clone> skips the download. JOBS limits the processors used (default 6).
# The compiler image is made with: docker build -t heisenbox-toolchain guest
set -euo pipefail

COMMIT=d59ab26ddaedcd575ffb6a1f5e9711f7d6d2d9f2
URL=https://github.com/mc-imperial/sctbench
IMAGE=heisenbox-toolchain

[ $# -eq 1 ] || { echo "usage: $0 OUT" >&2; exit 2; }
recipe=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
out=$(cd "$1" && pwd)

src=${SCTBENCH_SRC:-}
if [ -z "$src" ]; then
  src=${TMPDIR:-/tmp}/sctbench-$COMMIT
  if ! git -C "$src" cat-file -e "$COMMIT^{commit}" 2>/dev/null; then
    git init -q "$src"
    git -C "$src" fetch -q --depth 1 "$URL" "$COMMIT"
  fi
fi

# Only committed files of the pinned revision reach the build, whatever state the clone is in.
git -C "$src" archive "$COMMIT" \
    benchmarks/chess benchmarks/concurrent-software-benchmarks benchmarks/conc-bugs \
    benchmarks/inspect_benchmarks benchmarks/inspect_examples benchmarks/safestack \
    benchmarks/splash2 \
    benchmarks/parsec-2.0/pkgs/kernels/streamcluster \
    benchmarks/parsec-2.0/pkgs/kernels/streamcluster2 \
    benchmarks/parsec-2.0/pkgs/kernels/streamcluster3 \
    benchmarks/radbench/Benchmarks/bug{1,2,3,4,5,6}/src |
  docker run --rm -i --network none --cpus "${JOBS:-6}" -e JOBS="${JOBS:-6}" \
    -v "$recipe":/recipe:ro -v "$out":/out "$IMAGE" bash /recipe/build-programs.sh
