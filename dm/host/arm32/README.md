# Experimental ARM32 loader

This standalone linker processes trusted ARM ELF32 shared objects and NSO0 v0
modules as data. Run the opt-in test from the repository root with an Android NDK
available through `ANDROID_NDK_HOME` and a host C compiler with ASan and UBSan.

```sh
sh dm/host/arm32/tests/run.sh
```

The script builds three ARMv7 ELF fixtures and tests two synthetic NSOs with
raw and compressed segments. It runs the host tests twice (optimized and sanitized) and cross-compiles a test
executable for Android ARM64. It removes the temporary directory on exit.
It never installs or launches anything on a device.

## NSO input

Use `a32_load_nso` with a complete set of NSO buffers and the process NPDM.
The loader checks the META instruction and address flags. The caller must
verify which title and build the modules belong to. Each module needs text
at zero, page-aligned read-only and data segments in order, MOD0 in text,
a terminated dynamic table in initialized data and matching dynstr and
dynsym descriptions in rodata. The importer supplies the LZ4 decoder and
SHA-256 checks for segments marked with a hash. No program code executes.

The returned image includes zero-filled padding up to 16 KiB alignment.
The NSO BSS size determines the writable extent. The MOD0 BSS interval must
fit inside it. A zero-sized untyped label can name the byte just beyond BSS,
but a relocation cannot write there. The ELF entry point is still `a32_load`.

## Contract

- Supply the complete module list in resolution order, with disjoint guest
  addresses. No file search or dependency loading takes place. The test limits
  are 64 modules, 16 load segments per module and 256 MiB of combined images.
- The linker copies file-backed load segments, zero-fills BSS, validates the
  dynamic tables and resolves symbols through SysV hashes. Metadata used during
  relocation must remain read-only. Only writable guest data can be patched.
- The first visible provider wins. Local and protected definitions bind within
  their defining module. Explicit guest imports handle remaining references.
  An unresolved weak symbol gets zero before any addend. A required unresolved
  symbol discards the entire set. The only test import is a mock guest address.
- The supported REL forms are ARM RELATIVE, ABS32, GLOB_DAT and JUMP_SLOT.
  Guest words are little-endian. The fixtures use zero addends for GOT and PLT
  binding. Image bytes returned by the API are borrowed until `a32_free`.
- The translation index validator checks the version, lengths, alignment and
  range of offsets. It cannot authenticate translated code or identify a build.

## Optional ARM64 translation

Pass the source root of [nxnative at 3886f9fb](https://github.com/seedds/nxnative/tree/3886f9fb13ee4eefca904d7d52aa7b17dc6380bf)
as the only argument. The normal tests above require no external translator.
Use Python 3 and Clang for this additional test.

```sh
sh dm/host/arm32/tests/run.sh "$NXNATIVE_ROOT"
```

The runner uses `prepare_encoder.py` to check Git blob IDs for
`dm/tools/arm32_xlate.c`, `dm/host/arm32.h`, `dm/host/arm32_entry.S` and the MIT
license. An extracted source subset with `LICENSE-nxnative` works too. It
copies the ABI header and entry assembly into the temporary directory and
extracts the instruction encoder into `a32_encoder.inc`. It replaces a signed
left shift of a negative branch displacement with multiplication by four.
The upstream command-line parser, image decoder and file writer are omitted.
See [the license](LICENSE-nxnative) for attribution.

For an embedding test, run `python3 prepare_encoder.py "$NXNATIVE_ROOT" "$build"`
from this directory, then add `translate.c` and the private include path
`-I"$build"` to the loader test target. The loader keeps ownership of guest
images. Call `a32_translate` on a fully linked set with a combined output limit
in bytes. Free its independent result with `a32_translation_free`. Only one
aligned executable segment per module is supported. The translator requires
64 KiB module alignment in the ABI's module window. It caps code at 128 MiB
per module and rejects out-of-range branch displacements. Temporary branch
fixups and allocation capacity are additional to the output limit.

The v1 index records one ARM64 byte offset per four-byte guest word. Earlier
ELF virtual addresses are filled with ARM NOPs so the offsets remain relative
to the module base. NSO text begins at zero. The output includes fallback
trampolines for words the encoder cannot translate directly. Counts include
embedded constants and padding. They cannot predict how often a running game
would enter fallback. This target does not implement a fallback interpreter.

The test runner statically links the synthetic ARM64 results with a 16 KiB
metadata page before each module. On Apple silicon it checks the linked bytes
against a fresh translation before executing eight cases with mock services.
Android checks cover linking and the dispatch branch in the executable and
shared library. They do not run on a device.

## Experimental Android code cache

The host tool and the Android packer share the same in-process loader and
encoder. Choose an absolute work directory outside this repository and the
dump. Use the pinned source above. On macOS run the following commands from
the repository root. On Linux use the .so suffix for the host library.

```sh
python3 dm/host/arm32/build_packer.py "$NXNATIVE_ROOT" "$WORK/host"
export PN_A32_PACK_LIB="$WORK/host/libpna32pack.dylib"
python3 dm/tools/tests/test_pack_arm32.py
python3 scripts/pack_android.py "$DUMP" --experimental-arm32 --in-process --code-only --out "$WORK/code"
python3 scripts/pack_android.py "$DUMP" --experimental-arm32 --in-process --keep-code --out "$WORK/code"
```

Use a dedicated output directory and trusted local inputs only. The packer
selects the newest update by default. Pass `--version 0` for the base or the
decimal update number for a specific build. It checks the process flags and
program ID, then links main, any subsdk0 through subsdk9 in numeric order,
and sdk. Only unmodified program 0 is supported. A cache miss rebuilds the
whole set in a temporary directory. Verification must succeed before an atomic
rename replaces the old file. With `--keep-code` a miss or damaged cache
stops the operation and leaves the file alone.

To include the native library, Python module and license in an experimental
Android build, first prepare the usual native on-device stage and then run

```sh
python3 dm/host/arm32/build_packer.py "$NXNATIVE_ROOT" "$NX_PACK_STAGE/lib" --ndk "$ANDROID_NDK_HOME"
```

Add `-PnxArm32Pack=true` to the normal Gradle invocation with the native pack
engine. The phone loads the packaged arm64-v8a library by name. The switch
defaults to off. The code-only launcher below also requires a pinned source
root and an isolated development application ID.

### Opt-in Android preparation

Run from the repository root after preparing the stage above. The example
uses an existing ARM64 profile to satisfy the normal Gradle configuration.
The ARM32 test has no game profile dependency.

```sh
(cd android/app && ./gradlew nxPackAssets nxPackJni compileDebugJavaWithJavac \
    -PnxApp=peanuts -PnxAppId=arm32test -PnxGames=0100276009872000 \
    -PnxGenericHost=true -PnxArm32Pack=true -PnxArm32Source="$NXNATIVE_ROOT" \
    -PnxPackStage="$NX_PACK_STAGE")
```

The isolated build's single-folder Add game and on-device Prepare flows
check the newest version's process flags and program ID. A matching 32-bit
folder opens a separate code-only screen with Prepare and Test startup
actions. The experiment supports unpacked folders only. It does not create
a library card, shaders, a save or an ARM64 manifest. Unsupported or failed
preparation never authorizes a launch. A successful preparation must precede
Test startup on that screen. Both activities are internal and disabled in
standard builds. This path is for trusted local test inputs only.

The pack process runs `scripts/prepare_arm32.py` in PN's embedded Python.
It writes a temporary identity record outside the code directory. The
launcher process opens the selected build from private storage and binds
its pin through JNI once. The `--arm32-prepared` route accepts no path,
pin or extra arguments. It is mutually exclusive with the older compiled
fixture route. Ordinary host arguments continue to use the ARM64 path.

### arm32.pack v1

All integers are little-endian. The format constants are in
`scripts/pack_arm32.py`. Bump the format for layout changes and the runtime
ABI when the host contract changes.

- The 68-byte header identifies the format, runtime ABI, module count,
  update, title, NPDM length and native source revision. The next 32 bytes
  are SHA-256 of the header, the NPDM digest and each module's descriptor
  (last three fields zero) followed by its raw NSO digest, in load order.
- The complete NPDM precedes the modules. Each module has a 60-byte descriptor
  containing name, build ID prefix, NSO length, guest base, image size, text
  size, translated size, lowered count and fallback count. The raw NSO and
  v1 index follow, then zero padding to a 16 KiB file offset and ARM64 code.
- The final 32 bytes are SHA-256 of all preceding bytes. Reuse checks the
  source bytes, bounds, index, padding, checksum and exact file length. The
  checksum detects damage. It provides no authentication. Keep the cache
  private because it contains game code. Never commit or distribute it.

The cache contains no RomFS, shaders or launch manifest. The ARM64 reader
rejects it, including when mixed with an ARM64 pack. Guest thread scheduling,
additional services and game profiles remain separate work.

## Experimental generic host

The Android generic host exposes the four functions in `runtime.h` only
when built with a pinned source root. The normal host and per-title builds
omit the runtime. Use a separate build directory for the experiment.

```sh
cmake -S android/host -B "$WORK/arm32-host" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=33 \
    -DNX_GENERIC_HOST=ON -DNX_ARM32_SOURCE="$NXNATIVE_ROOT"
cmake --build "$WORK/arm32-host" --target nxhost
sh dm/host/arm32/tests/runtime.sh "$NXNATIVE_ROOT"
```

The test builds a private synthetic pack and embeds its identity in the test
executable. On Apple silicon it runs optimized and sanitizer builds, then
cross-compiles the Android test. No device is involved. The fixture covers a
call into a second 64 KiB dispatch slot, SVC and HLE callbacks, TLS, stack,
relocations, writes, invalid targets, malformed packages and cleanup.

### Trust and ownership

Only use trusted local inputs. Translated instructions execute with the host
process's privileges. For `nxhost_arm32_open`, supply the expected title,
update, packer revision and SHA-256 of the **entire** package including its
trailer. Record the digest at trusted creation or after independent validation.
Reading a digest from a potentially modified file at launch defeats this check.
A trusted in-process caller can pass an `arm32_pin_sink` callback to
`pack_android.main`. This forces fresh translation and rejects `--keep-code`.
The packer hashes the bytes as it writes them, verifies the staged file
against that digest and delivers the pin only after the atomic rename.
The 76-byte pin contains the little-endian title (8 bytes) and update
(4 bytes), the encoder revision (32 bytes) and full digest (32 bytes).
Ordinary cache reuse never produces a pin. Do not save one beside the cache.

`Arm32Store` keeps the active pin and slot number under the app's no-backup
directory, keyed by title and numeric update. A writer locks that build,
prepares the inactive slot and verifies it before atomically replacing
the current record. An interrupted rewrite leaves the previous selection
intact. Each build may retain two code files. The next preparation reuses
the inactive slot. `Arm32Package.verify` checks the
directory, header, identity and whole-file digest before JNI startup.
`a32_open_package` opens the directory and its fixed `arm32.pack` entry
without following links at either step. It rejects a `pack.tsv` entry,
including a dangling symlink. Native execution checks the pin against the
snapshot it actually uses, so replacing a file after Java preflight does
not authorize different code. The ordinary ARM64 reader continues to
reject mixed folders.

The host snapshots a regular file up to 384 MiB, checks its identity, verifies
the v1 layout and key, and relinks the original NSOs. Each instance reserves
a separate 4 GiB window. The module views returned by `nxhost_arm32_module`
expire on close. Read their contents only between calls and after waiting
for every guest worker that can write to the region.
Use one owner per instance and close it outside callbacks.

- `NX_A32_INSPECT` maps images, indexes and translations read-only. Calls
  are disabled. This mode also works when a host page spans rodata and data.
- `NX_A32_EXECUTE` enables writes for guest data, a guarded 1 MiB stack and
  one TLS block. It refuses layouts that would make read-only segments
  writable. Only the translated instructions receive execute permission,
  after the private copy has been sealed against writes.
- `nxhost_arm32_call` takes an aligned guest text address and four argument
  words. It returns r0 after the guest returns to the sentinel. GetSystemTick
  and the memory and thread services below run directly. Only the main thread can use
  synchronous callbacks for other SVCs and HLE slots. Unsupported services,
  fallback instructions and bad indirect targets stop the call and require
  a fresh instance. The runtime has no general guest fault recovery or time limit.
  Run only the synthetic test programs until the service bridge is ready.

### GetSystemTick and direct counter reads

The ARM32 SVC trampoline handles the exact immediate 0x1e before consulting
the optional test callback. It waits for PN's guest clock and reads the
counter once. The guest receives the low word in r0 and the high word in r1.
There is no separate result code. Other registers are preserved. The existing
ARM64 dispatch path and its compatibility rules are unchanged.

The A32 instructions `MRRC p15,0,Rt,Rt2,c14` (CNTPCT) and
`MRRC p15,1,Rt,Rt2,c14` (CNTVCT) use the same clock as GetSystemTick.
Each executed read takes one sample and writes its low and high words
to Rt and Rt2 respectively. Both counters share the same time origin.

Run the experimental host in its own process. PN's clock and SDK detection
are process-wide. The standalone runtime test supplies fixed tick values
to check rollover, the maximum value, register preservation and refusal of
an unknown immediate with the same low byte. The NDK assembles the ARMv7
test in `tests/counter.S`. It exercises nonadjacent register pairs, condition
flags and a skipped read. A separate unsupported MRRC must trap without
reading the clock.

### Guest memory services

For execution, the instance tracks the state of every 4 KiB guest page
inside its reserved 4 GiB window. The service lock serializes memory changes
and checked pointer accesses. Only the main thread may change mappings,
heap size or permissions, and only when no worker is running. Translated
guest loads and stores bypass this lock. A sleeping worker still counts
as running.

| SVC | Arguments | Behavior |
| --- | --- | --- |
| 0x01 SetHeapSize | r1 size | Grows or shrinks in 2 MiB units. Returns a guest address in r1. |
| 0x02 SetMemoryPermission | r0 address, r1 size, r2 permissions | Applies no access, read-only or read/write to heap pages. |
| 0x04 MapMemory | r0 destination, r1 source, r2 size | Moves writable heap pages into the stack region and denies access to the source. |
| 0x05 UnmapMemory | Same three arguments | Requires an exact, unused mapping. Copies contents back and revokes destination access. |
| 0x06 QueryMemory | r0 output, r2 query address | Writes 40 bytes of MemoryInfo to a checked guest span and returns zero PageInfo in r1. |

The experimental heap budget uses PN's default application pool minus
module image sizes. Released pages read as zero on regrowth. Up to 64
moves may coexist. A live move prevents shrinking through the source or
changing its permissions. The runtime checks ranges before computing host
pointers. A host protection failure that might leave a partial change
invalidates the instance.

Mappings and protection changes require complete native pages. A 16 KiB
host refuses a request that covers only part of a native page. The
synthetic runtime currently supports heap-to-stack moves and heap
permissions only. Memory attributes, general fault recovery, and full
process resource accounting remain outside this test.

### Guest thread queries

Each guest thread owns a register context, a guarded stack and a TLS block.
Main calls start with fresh registers. Live workers retain their register
state, stack and TLS across calls. The initial handle (0x1001) and ID (0x51) follow PN's first
allocation in a private handle namespace. The current-thread alias
0xffff8000 resolves to the calling guest thread. The guest handle table is
private to each instance. Execution requires a priority from 0 to 63 and default core from
0 to 3 in NPDM META bytes 0x0e and 0x0f.

| SVC | Query | Handle | Output |
| --- | --- | --- | --- |
| 0x0c | GetThreadPriority | r1 | Result in r0, priority in r1 |
| 0x0e | GetThreadCoreMask | r2 | Result in r0, ideal core in r1, affinity in r2 and r3 |
| 0x10 | GetCurrentProcessorNumber | none | Guest core in r0 |
| 0x25 | GetThreadId | r1 | Result in r0, ID in r1 and r2 |

For paired registers the low word comes first. Invalid handles return 0xe401
and zero the corresponding outputs. The caller can continue. The guest core
is a logical assignment with one affinity bit. The test host does not pin a
physical CPU or register with the ARM64 scheduler.

### Worker lifecycle in synthetic calls

Each instance has eight worker slots. The initial thread creates and starts
workers. Handles remain queryable after exit until explicitly closed.
The owner reclaims closed slots on subsequent creation. Each worker
has a distinct host pthread, guest CPU state and trap target. All share
the instance's guest address space.

| SVC | Input | Behavior |
| --- | --- | --- |
| 0x08 CreateThread | r0 priority, r1 entry, r2 argument, r3 stack top, r4 processor | Returns Result in r0 and a dormant handle in r1. Processor -2 selects the NPDM default. |
| 0x09 StartThread | r0 worker handle | Launches once with the guest argument in r0. Returns Result in the caller's r0. |
| 0x0a ExitThread | none | Ends the calling thread. Main exit returns zero to the host and prevents reentry. |

A stack top at the end of a live MapMemory destination adopts that mapping.
The mapped stack must be at least 16 KiB. It stays reserved through worker
exit until its handle closes and the last waiter releases it. Unmapping
then returns the worker's stack writes to the heap. For synthetic entries
without a mapping, the host provides a 1 MiB stack below a 16 KiB aligned
top. Both paths require 16 KiB guard space and a separate 16 KiB TLS block.

### Persistent workers and synchronization

A successful main call can return while workers run. Use an explicit guest
wait before consuming results. A worker that returns through LR or calls
an unsupported service traps the instance. The main thread observes worker
failures at call boundaries and during blocking waits.

| SVC | Input | Behavior |
| --- | --- | --- |
| 0x0b SleepThread | Signed nanoseconds in r0 and r1 | Sleeps for a positive interval. Nonpositive values yield the host thread. |
| 0x16 CloseHandle | Thread handle in r0 | Invalidates the public handle. A running thread continues. |
| 0x18 WaitSynchronization | Timeout in r0 and r3, array address in r1, count in r2 | Returns Result in r0 and the first completed index in r1 on success. |
| 0x19 CancelSynchronization | Thread handle in r0 | Interrupts the current or next wait once. Sleep is independent. |

Wait accepts zero to 64 thread handles. The runtime checks the full guest
array against a module segment, the caller's stack or TLS, or accessible
heap and mapped pages before reading it. It retains the resolved targets while blocked. A zero timeout
polls and a negative timeout waits indefinitely. A zero count waits only
for cancellation or timeout. A slot can be reused after handle closure,
worker termination and release by the last waiter. Reuse clears private stacks and TLS and assigns a new handle and ID.
Mapped stacks retain their data for copy-back.

The standalone host uses monotonic time for waits and sleeps. It does not
model guest pause, deterministic timing or yield priority. Events and
other kernel objects are outside this thread-only implementation. Shutdown,
main exit and terminal traps wake sleeping or waiting workers and join them
before unmapping memory. Shutdown is cooperative. A guest loop which never
exits, sleeps or waits can still block teardown.

The standalone test requires two workers to rendezvous. It checks close
during a registered wait, reuses one slot for 24 workers, verifies stale
handle rejection and exercises terminal traps. Its registration hook is
compiled only into the standalone tests.

## AYN Thor device check

Probe 15 builds PN's generic `libnxhost.so` and JNI launcher `libnxlaunch.so`
together with a test-only Android application. Its assets are synthetic NSOs prepared by the packer.
The test embeds their expected hashes. It does not read games or PN app data.
The package is `dev.pnprobe.a32` version 1.13. Installing updates the earlier
probe if signed with the same local test key. Use a disposable Android test
keystore with the standard debug password. Never use a release signing key.

Set `ANDROID_HOME`, `ANDROID_NDK_HOME` and `PROBE_KEYSTORE` to absolute paths.
Run the Gradle commands above first to stage the embedded packer.
Use a separate output directory. The build needs CMake, Ninja, Android
platform 36, Build Tools 36.0.0 and JDK 17. The script also runs JVM tests
for package recognition, the launcher transcript and the exit record.
Each cold start tests missing and mismatched pins and mixed pack folders
before launching the trusted synthetic cache.

```sh
thor=dm/host/arm32/tests/thor
sh "$thor/build.sh" "$NXNATIVE_ROOT" "$WORK/probe"
ADB="$ANDROID_HOME/platform-tools/adb" sh "$thor/run.sh" "$WORK/probe/Probe15.apk"
```

The second command installs the probe and cold-starts it three times. It
checks the current process's log and matches the native page size against
the device. Set `ANDROID_SERIAL` when several devices are connected. The
deliberate unsupported instruction must stop its call. The final instance
must have clean data and reject an SVC without a handler. The original eight
cross-module calls use mock services. Eight additional calls execute
CNTPCT, GetSystemTick and CNTVCT in order with no service callback. The
guest stores all three 64-bit results in BSS. The values must never decrease
within or between calls and must advance over the test interval. Independent
19.2 MHz monotonic samples bracket each group of three reads. The Mac
preflight uses a substitute clock. Only the Android probe uses the PN
clock. The probe checks 16 thread queries and starts two workers with
distinct stack, TLS, priority, core and identity checks. A third worker
must finish even when the parent traps. A separate instance checks
cross-call waits, cancellation, wait-any ordering, invalid arrays, timeouts,
sleep, yields and closed handle reuse. Closing with a sleeper and an
indefinite waiter must finish in under two seconds. A fresh instance exercises heap
resizing, permission boundaries, pointer validation, stack moves and a
worker's write surviving unmap. The Mac test also inspects native page
protections and checks that exhausting the move table preserves both
source and destination permissions.

Each cold start also runs three paired rounds. Both instances fill all eight
worker slots with matching guest addresses and handles. One instance traps
while the other must accept a fresh callback, cancel its workers, verify
their TLS and stack values and recover every mapped stack through unmap.
The standalone Mac test runs five rounds and checks that both 4 GiB windows
are released after each round.

### Synthetic Android process entry

Probe 15 runs the real PackEngine and PackNative with synthetic inputs in
a separate pack process. Small test classes supply app configuration and
cleanup. The packaged reference pin checks that fresh device output matches
the desktop translation. It never authorizes a launch. A second service
reopens the private store and starts the prepared package through the same
workflow as the experimental screen. The JNI launcher exits that service's
process when its host thread returns.

The fixture enters the first module with zero in r0 and the main thread
handle in r1. It queries its identity, creates a worker, waits for a result
from the second module, closes the handle and exits. No mock SVC or HLE
callback is installed for this launch. The parent requires the ordered host
log and a successful exit record. The device script also checks that the
child has stopped and the original probe process remains alive.

This covers the native launcher and synthetic ARM32 process entry. It
does not test game selection, profile loading, graphics or gameplay.
