#!/bin/sh
# Fetches the source of TinyCC: web/compiler/fetch.sh FOLDER. Git checks that it is this commit.
set -eu
commit=b7f9029d4683bb6081de7052bc5dbac2eb14c0bd
[ "$(git -C "$1" rev-parse HEAD 2>/dev/null)" = $commit ] && exit 0
rm -rf "$1"
git init -q "$1"
git -C "$1" fetch -q --depth 1 https://github.com/TinyCC/tinycc $commit
git -C "$1" checkout -q FETCH_HEAD
