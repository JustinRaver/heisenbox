#!/bin/sh
# Fetches the source of the kernel into a folder and checks it.
set -e
file=linux-$(cat "$(dirname "$0")/kernel/version").tar.xz
[ -f "$1/$file" ] || curl -fsSL -o "$1/$file" "https://cdn.kernel.org/pub/linux/kernel/v6.x/$file"
(cd "$1" && sha256sum -c --quiet -) < "$(dirname "$0")/kernel/sha256"
