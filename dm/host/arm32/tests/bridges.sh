#!/bin/sh
set -eu
src=$(cd "$(dirname "$0")/.." && pwd)
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
python3 "$src/prepare_encoder.py" "$1" "$build"
python3 "$src/gen_bridges.py" "$build/a32_forced.inc"
cc -std=c11 -Wall -Wextra -Werror -O1 -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$src" -I"$build" "$src/bridges.c" "$src/tests/bridges.c" -o "$build/bridges"
"$build/bridges"
