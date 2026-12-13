#!/bin/sh
# ANDROID_NDK_HOME=<ndk> sh tests/run.sh
set -eu
if [ "$#" -gt 1 ]; then echo "usage: sh tests/run.sh [nxnative source root]" >&2; exit 1; fi
vendor=
if [ "$#" -eq 1 ]; then vendor=$(cd "$1" && pwd); fi
cd "$(dirname "$0")/.."
src=$PWD
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
case $(uname -s) in
    Darwin) host=darwin-x86_64 ;;
    Linux) host=linux-x86_64 ;;
    *) echo "Use an NDK on macOS or Linux" >&2; exit 1 ;;
esac
bin="${ANDROID_NDK_HOME:?Set ANDROID_NDK_HOME}/toolchains/llvm/prebuilt/$host/bin"
for name in main worker service; do
    "$bin/armv7a-linux-androideabi31-clang" -nostdlib -shared -fPIC \
        -Wl,--hash-style=sysv,-z,now,-z,max-page-size=4096,--pack-dyn-relocs=none \
        "$src/tests/$name.S" -o "$name.elf"
done
imp="$src/../../peanuts/import"
if [ -n "$vendor" ]; then
    python3 "$src/prepare_encoder.py" "$vendor" "$tmp"
fi
build() {
    cc=$1
    shift
    if [ -n "$vendor" ]; then
        set -- -DTEST_A32_TRANSLATE -I. "$src/translate.c" "$src/tests/translation.c" "$@"
    fi
    "$cc" -std=c11 -Wall -Wextra -Werror -pedantic -I"$src" \
        "$src/loader.c" "$src/nso.c" "$imp/nx_lz4.c" "$imp/nx_crypto.c" \
        "$src/tests/test.c" "$src/tests/test_nso.c" "$@"
}
build "${CC:-cc}" -O2 -o test
./test
build "${CC:-cc}" -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -o sanitized
./sanitized
android="$bin/aarch64-linux-android33-clang"
if [ -z "$vendor" ]; then
    build "$android" -O2 -o test-android
    echo 'Compiled Android arm64-v8a test executable (cross-build only)'
    exit 0
fi

# Statically link only the synthetic translations. Keep a 16 KiB metadata
# page immediately before each ARM64 code buffer for PC-relative operations.
echo '.text' > guests.S
for i in 0 1 2; do
    cat >> guests.S <<ASM
.p2align 14
.long $((4194304 + i * 65536))
.space 16380
.globl _guest$i, _end$i
_guest$i:
.incbin "guest$i.code"
_end$i:
ASM
done
build_execution_test() {
    compiler=$1
    shift
    build "$compiler" -DTEST_A32_EXECUTE -O1 "$src/tests/execute.c" "$@"
}
if [ "$(uname -s)-$(uname -m)" = Darwin-arm64 ]; then
    build_execution_test "${CC:-cc}" -D_DARWIN_C_SOURCE arm32_entry.S guests.S -o smoke \
        -fsanitize=address,undefined -fno-sanitize-recover=all
    ./smoke
fi

# Avoid PLT veneers that overwrite w17 between the dispatcher and the HLE trap.
convert="$src/../../../android/host/macho_asm_to_elf.py"
python3 "$convert" guests.S guests_elf.S
python3 "$convert" arm32_entry.S entry_elf.S
printf '%s\n' '.hidden arm32_dispatch_indirect' '.hidden arm32_hle_trampoline' >> entry_elf.S
build_execution_test "$android" entry_elf.S guests_elf.S -fPIE -pie -o test-android
build_execution_test "$android" entry_elf.S guests_elf.S -fPIC -shared -Wl,-z,defs,-z,max-page-size=16384 -o libtest.so
for target in test-android libtest.so; do
    "$bin/llvm-objdump" -d --no-show-raw-insn "$target" > disassembly
    sed -n '/<arm32_dispatch_indirect>:/,/<arm32_hle_trampoline>:/p' disassembly |
        grep -E 'b[.]eq[[:space:]]+.*<arm32_hle_trampoline>' >/dev/null
    if grep -q 'arm32_hle_trampoline@plt' disassembly; then exit 1; fi
    echo "PASS Android ARM64 $target direct HLE branch (cross-build only)"
done
