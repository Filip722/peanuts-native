#!/bin/sh
# Build a local synthetic test only. No APK is installed here.
set -eu
umask 077
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/../.." && pwd)
root=$(cd "$src/../../.." && pwd)
vendor=$(cd "${1:?pinned nxnative source root}" && pwd)
out=${2:?absolute build directory outside the repository}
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
test -s "$key" || exit 1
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
stage="$root/android/app/build/nxpack"
cp -R "$stage/assets/pack" assets/
cp -R inputs assets/
for name in libpython3.14.so libnxpack.so libpna32pack.so; do
    cp "$stage/jni/arm64-v8a/$name" "$lib/"
done
unzip -p assets/pack/tools.zip scripts/prepare_arm32.py | cmp - "$root/scripts/prepare_arm32.py"
unzip -p assets/pack/tools.zip scripts/pack_arm32.py | cmp - "$root/scripts/pack_arm32.py"
cmake -S "$root/android/app/src/main/cpp" -B "$out/native" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=33 -DNX_GENERIC_HOST=ON \
    -DNX_ARM32_SOURCE="$vendor" -DNX_ARM32_LAUNCH_FIXTURE= -DNX_ARM32_PREPARED=ON
cmake --build "$out/native" --target nxlaunch -j 6
host="$out/native/host/libnxhost.so"
"$bin/llvm-strip" --strip-debug -o "$lib/libnxlaunch.so" "$out/native/libnxlaunch.so"
"$bin/llvm-readelf" -d "$lib/libnxlaunch.so" | grep -F '[libnxhost.so]'
"$bin/llvm-nm" -D "$lib/libnxlaunch.so" | grep ' T Java_dev_nxnative_android_Native_start$'
"$bin/llvm-nm" -D "$lib/libnxlaunch.so" | grep ' U nxhost_main$'
cp fixture.pin assets/fixture.pin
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
main="$root/android/app/src/main/java/dev/nxnative/android"
ondevice="$root/android/app/src/ondevice/java/dev/nxnative/android"
verifier="$main/Arm32Package.java"
javac --release 17 -d jvm "$verifier" "$main/Arm32Store.java" "$here/Arm32StoreTest.java" \
    "$main/ShaderLibs.java" "$ondevice/Arm32Shaders.java" "$here/Arm32ShadersTest.java"
java -cp jvm dev.nxnative.android.Arm32ShadersTest
java -cp jvm dev.nxnative.android.Arm32StoreTest code/arm32.pack fixture.pin compact/arm32.pack
echo 'PASS private store publication, reopen, concurrent writers and failure recovery'
javac --release 17 -d jvm "$here/LaunchResult.java" "$here/LaunchResultTest.java" "$verifier" "$here/Arm32PackageTest.java"
java -cp jvm dev.nxnative.android.Arm32PackageTest code/arm32.pack fixture.pin
echo 'PASS JVM package recognition, pin mismatch and modified cache checks'
java -cp jvm dev.pnprobe.a32.LaunchResultTest
echo 'PASS JVM launch record checks'
javac --release 17 -cp "$jar" -d classes "$verifier" "$main/Arm32Store.java" \
    "$main/ShaderLibs.java" "$ondevice/Arm32Shaders.java" \
    "$ondevice/PackEngine.java" "$ondevice/Arm32Workflow.java" "$here/PrepareService.java" "$here/ProbeConfig.java" \
    "$here/MainActivity.java" "$here/LaunchService.java" "$here/LaunchResult.java"
"$bt/d8" --min-api 33 --lib "$jar" --output . classes/dev/pnprobe/a32/*.class classes/dev/nxnative/android/*.class
"$bt/aapt2" link -I "$jar" --manifest "$here/AndroidManifest.xml" -A assets -o unsigned.apk
zip -q unsigned.apk classes.dex "$lib"/*.so
"$bt/zipalign" -f -P 16 4 unsigned.apk aligned.apk
"$bt/apksigner" sign --ks "$key" --ks-pass pass:android --out Probe15.apk aligned.apk
"$bt/apksigner" verify --verbose Probe15.apk
"$bt/zipalign" -c -P 16 4 Probe15.apk
"$bt/aapt" dump badging Probe15.apk | grep -E '^package:|launchable-activity|^native-code:|sdkVersion|targetSdkVersion'
"$bt/aapt" dump permissions Probe15.apk
mv Probe15.apk "$out/Probe15.apk"
