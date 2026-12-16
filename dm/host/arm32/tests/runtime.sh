#!/bin/sh
# Opt-in host test. Executes only the original fixture pinned into this test.
set -eu
vendor=$(cd "${1:?supply pinned nxnative root}" && pwd)
src=$(cd "$(dirname "$0")/.." && pwd)
imp="$src/../../peanuts/import"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
export PYTHONDONTWRITEBYTECODE=1
PN_A32_PACK_LIB=$(python3 "$src/build_packer.py" "$vendor" "$tmp")
export PN_A32_PACK_LIB
python3 "$src/prepare_encoder.py" "$vendor" "$tmp"
if [ "${2:-}" = --movie ]; then
    "${CC:-cc}" -std=c11 -D_DARWIN_C_SOURCE -O1 -Wall -Wextra -Werror -fsanitize=address,undefined \
        -fno-sanitize-recover=all -I"$src" "$src/movie.c" "$src/tests/movie.c" -o test-movie
    ./test-movie 2>/dev/null
    exit 0
fi
if [ "${2:-}" = --audren ]; then
    test "$(uname -s)-$(uname -m)" = Darwin-arm64 || { echo "Requires Apple Silicon"; exit 1; }
    "${CC:-cc}" -DNX_ARM32_PREPARED -std=c11 -D_DARWIN_C_SOURCE -O1 -Wall -Wextra -Werror \
        -fsanitize=address,undefined -fno-sanitize-recover=all -Wl,-dead_strip -I. -I"$src" -I"$src/../../gfx/nvn/include" \
        "$src/memory.c" "$src/../audren_mix.c" "$src/tests/audren.c" -o test-audren
    ./test-audren
    exit 0
fi
case $(uname -s) in
    Darwin) host=darwin-x86_64 ;;
    Linux) host=linux-x86_64 ;;
    *) exit 1 ;;
esac
bin="${ANDROID_NDK_HOME:?Set ANDROID_NDK_HOME}/toolchains/llvm/prebuilt/$host/bin"
if [ "${2:-}" = --display ] || [ "${2:-}" = --pools ] || [ "${2:-}" = --descriptors ] || [ "${2:-}" = --samplers ] || [ "${2:-}" = --queues ] || [ "${2:-}" = --textures ] || [ "${2:-}" = --syncs ] || [ "${2:-}" = --cmds ]; then
    test "$(uname -s)-$(uname -m)" = Darwin-arm64 || { echo "Requires Apple Silicon"; exit 1; }
    test_src=pools
    if [ "$2" = --display ]; then
        test_src=display
        python3 "$src/tests/runtime_fixture.py" "$bin" --display
    fi
    python3 "$src/gen_bridges.py" a32_forced.inc
    "${CC:-cc}" -DNX_ARM32_PREPARED -std=c11 -D_DARWIN_C_SOURCE -O1 -Wall -Wextra -Werror \
        -fsanitize=address,undefined -fno-sanitize-recover=all -I. -I"$src" -I"$src/../../gfx/nvn/include" \
        "$src/memory.c" "$src/loader.c" "$src/nso.c" "$imp/nx_lz4.c" "$imp/nx_crypto.c" \
        "$src/bridges.c" "$src/graphics.c" "$src/movie.c" "$src/tests/movie_null.c" "$src/../audren_mix.c" "$src/tests/pcmout.c" "$src/tests/$test_src.c" arm32_entry.S -o "test-$test_src"
    "./test-$test_src" "$2"
    exit 0
fi
python3 "$src/tests/runtime_fixture.py" "$bin" --invalid-threads
build() {
    cc=$1
    shift
    "$cc" -DNX_A32_SYNC_TEST -DNX_ARM32_LAUNCH_FIXTURE -std=c11 -Wall -Wextra -Werror -pedantic -I. -I"$src" "$src/runtime.c" "$src/memory.c" "$src/loader.c" \
        "$src/nso.c" "$imp/nx_lz4.c" "$imp/nx_crypto.c" "$src/tests/runtime.c" "$src/tests/launch.c" "$@"
}
if [ "$(uname -s)-$(uname -m)" = Darwin-arm64 ]; then
    build "${CC:-cc}" -D_DARWIN_C_SOURCE -O2 arm32_entry.S -o runtime
    ./runtime
    build "${CC:-cc}" -D_DARWIN_C_SOURCE -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
        -fno-omit-frame-pointer arm32_entry.S -o sanitized
    ./sanitized
fi
python3 "$src/../../../android/host/macho_asm_to_elf.py" arm32_entry.S entry_elf.S
build "$bin/aarch64-linux-android33-clang" -D_GNU_SOURCE -O2 "$src/entry_android.S" \
    -fPIE -pie -Wl,-z,max-page-size=16384 -o runtime-android
echo "PASS Android arm64-v8a runtime test cross-build"
