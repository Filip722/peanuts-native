#!/bin/sh
# Build a local synthetic test only. No APK is installed here.
set -eu
umask 077
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/../.." && pwd)
root=$(cd "$src/../../.." && pwd)
vendor=$(cd "${1:?pinned nxnative source root}" && pwd)
host=${2:?absolute path to opt-in arm64 libnxhost.so}
out=${3:?absolute build directory outside the repository}
key=${PROBE_KEYSTORE:?absolute path to local test keystore}
sdk=${ANDROID_HOME:?Android SDK root}
ndk=${ANDROID_NDK_HOME:?Android NDK root}
bt="$sdk/build-tools/36.0.0"
jar="$sdk/platforms/android-36/android.jar"
case $(uname -s) in
    Darwin) platform=darwin-x86_64 ;;
    Linux) platform=linux-x86_64 ;;
    *) exit 1 ;;
esac
bin="$ndk/toolchains/llvm/prebuilt/$platform/bin"
test -s "$host" && test -s "$key" || exit 1
mkdir -p "$out"
cd "$out"
case "$PWD/" in "$root/"*) echo "Use a build directory outside the repository"; exit 1;; esac
out=$PWD
tmp=$(mktemp -d "$out/apk.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
export PYTHONDONTWRITEBYTECODE=1
PN_A32_PACK_LIB=$(python3 "$src/build_packer.py" "$vendor" "$tmp")
export PN_A32_PACK_LIB
python3 "$src/tests/runtime_fixture.py" "$bin"
if [ "$platform-$(uname -m)" = darwin-x86_64-arm64 ]; then
    python3 "$src/prepare_encoder.py" "$vendor" "$tmp"
    imp="$src/../../peanuts/import"
    cc -O2 -std=c11 -D_DARWIN_C_SOURCE -Wall -Wextra -Werror -I. -I"$src" "$here/probe.c" \
        "$src/runtime.c" "$src/memory.c" "$src/nso.c" "$src/loader.c" "$imp/nx_lz4.c" "$imp/nx_crypto.c" arm32_entry.S -o preflight
    echo 'Mac preflight with substitute clock'
    ./preflight
fi
lib=lib/arm64-v8a
mkdir -p "$lib" classes assets
cp code/arm32.pack assets/code.pack
cp compact/arm32.pack assets/compact.pack
cp "$src/LICENSE-nxnative" assets/
"$bin/llvm-strip" --strip-debug -o "$lib/libnxhost.so" "$host"
"$bin/aarch64-linux-android33-clang" -O2 -std=c11 -Wall -Wextra -Werror -fPIC -shared \
    -I. -I"$src" "$here/probe.c" -L"$lib" -lnxhost -llog -Wl,-z,defs,-z,max-page-size=16384 -o "$lib/libprobe.so"
"$bin/llvm-readelf" -d "$lib/libprobe.so" | grep -F '[libnxhost.so]'
for op in open close call module; do
    "$bin/llvm-nm" -D "$lib/libprobe.so" | grep " U nxhost_arm32_$op$"
    "$bin/llvm-nm" -D "$lib/libnxhost.so" | grep " T nxhost_arm32_$op$"
done
"$bin/llvm-objdump" --disassemble-symbols=arm32_dispatch_indirect --no-show-raw-insn "$lib/libnxhost.so" |
    grep -E 'b[.]eq[[:space:]]+.*<arm32_hle_trampoline>'
javac --release 17 -cp "$jar" -d classes "$here/MainActivity.java"
"$bt/d8" --min-api 33 --lib "$jar" --output . classes/dev/pnprobe/a32/MainActivity.class
"$bt/aapt2" link -I "$jar" --manifest "$here/AndroidManifest.xml" -A assets -o unsigned.apk
zip -q unsigned.apk classes.dex "$lib/libprobe.so" "$lib/libnxhost.so"
"$bt/zipalign" -f -P 16 4 unsigned.apk aligned.apk
"$bt/apksigner" sign --ks "$key" --ks-pass pass:android --out Probe12.apk aligned.apk
"$bt/apksigner" verify --verbose Probe12.apk
"$bt/zipalign" -c -P 16 4 Probe12.apk
"$bt/aapt" dump badging Probe12.apk | grep -E '^package:|launchable-activity|^native-code:|sdkVersion|targetSdkVersion'
"$bt/aapt" dump permissions Probe12.apk
mv Probe12.apk "$out/Probe12.apk"
