#!/bin/sh
# Puts the page together: web/build.sh FOLDER. Needs build/guest.img, web/heisenbox.wasm and
# web/compiler/compiler.tar (see the Makefile).
set -eu
cd "$(dirname "$0")/.."
site=${1:?usage: web/build.sh FOLDER}
mkdir -p "$site/examples"
cp web/index.html web/page.css web/icon.svg web/*.js web/heisenbox.wasm "$site"
cp web/examples/*.c "$site/examples"
{
  printf 'heisenbox\n\n' && cat LICENSE
  printf '\n\nguest.img: Linux 6.18\n\n' && cat guest/LICENSE
  printf '\n\ncompiler.tar: TinyCC, then musl\n\n' && cat web/compiler/licences.txt
} > "$site/licences.txt"
gzip -9nc build/guest.img > "$site/guest.img.gz"
gzip -9nc web/compiler/compiler.tar > "$site/compiler.tar.gz"
