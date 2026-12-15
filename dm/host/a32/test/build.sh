#!/bin/sh
# Builds the a32 runtime's device tests with the NDK (ANDROID_NDK_HOME or the newest NDK under ANDROID_HOME):
#   sh dm/host/a32/test/build.sh <out dir>
# then push <out dir>/a32_rt_test and the fixture (python3 dm/tools/tests/a32_fixture_blob.py <out dir>/fixture.bin)
# to /data/local/tmp and run them there.
set -e
here=$(cd "$(dirname "$0")" && pwd); a32=$(dirname "$here"); out=${1:?out dir}
ndk=${ANDROID_NDK_HOME:-$(ls -d "${ANDROID_HOME:-$HOME/Android/Sdk}"/ndk/* | sort -V | tail -1)}
cc="$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android31-clang"
mkdir -p "$out"
build() { t=$1; shift; "$cc" -O2 -Wall -Wextra -Werror -std=gnu11 -I"$a32" -o "$out/$t" "$here/$t.c" "$@"; }
build a32_rt_test "$here/host_stub64.c" "$a32/a32_rt.c" "$a32/a32_entry.S"
build a32_mem_test "$a32/a32_mem.c"
build a32_os_test "$a32/a32_os.c" "$a32/a32_mem.c" "$a32/a32_rt.c" "$a32/a32_entry.S"
build a32_load_test "$here/host_stub64.c" "$a32/a32_load.c" "$a32/a32_mem.c" "$a32/a32_rt.c" "$a32/a32_entry.S"
build a32_bridge_test "$a32/a32_bridge.c" "$a32/a32_hostcall.S" "$a32/a32_mem.c"
build a32_boot "$a32/a32_start.c" "$a32/a32_load.c" "$a32/a32_os.c" "$a32/a32_mem.c" "$a32/a32_rt.c" "$a32/a32_entry.S"
echo "built: $out"
