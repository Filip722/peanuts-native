# Experimental ARM32 loader

This standalone linker processes trusted ARM ELF32 shared objects and NSO0 v0
modules as data. Run the opt-in test from the repository root with an Android NDK
available through `ANDROID_NDK_HOME` and a host C compiler with ASan and UBSan.

```sh
sh engine/host/arm32/tests/run.sh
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
sh engine/host/arm32/tests/run.sh "$NXNATIVE_ROOT"
```

The runner uses `prepare_encoder.py` to check Git blob IDs for
`dm/tools/arm32_xlate.c`, `dm/host/arm32.h`, `dm/host/arm32_entry.S` and the MIT
license. An extracted source subset with `LICENSE-nxnative` works too. It
copies the ABI header and entry assembly into the temporary directory and
extracts the instruction encoder into `a32_encoder.inc`. It replaces a signed
left shift of a negative branch displacement with multiplication by four.
The upstream command-line parser, image decoder and file writer are omitted.

PN adds a return ring to the three pinned files (`RING_*` in
`prepare_encoder.py`; each change must match the pinned text exactly once).
`BL` and `BLX` record the guest return address and the translated address
after the call in a 64-entry ring in `arm32_ctx_t`, then call with `bl` or
`blr`. The dispatcher first compares its target with the newest entry and, on
a match, returns with `ret`, which the CPU predicts. Translation is one word
at a time, so the recorded translated address is always the translation of the
recorded guest address: a match gives the lookup's own answer, and any other
target (switch tables, unwinding, recursion deeper than the ring) takes the
normal lookup. The ring uses x22 and x24 (its two halves) and w23 (the newest
entry), which `arm32_enter` saves, and changes no flags. A change to these files
changes the packer stamp, so the phone prepares the game's code again.
`tests/calls.S` checks calls and returns against the lookup's results.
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
python3 engine/host/arm32/build_packer.py "$NXNATIVE_ROOT" "$WORK/host"
export PN_A32_PACK_LIB="$WORK/host/libpna32pack.dylib"
python3 packer/tests/test_pack_arm32.py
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
python3 engine/host/arm32/build_packer.py "$NXNATIVE_ROOT" "$NX_PACK_STAGE/lib" --ndk "$ANDROID_NDK_HOME"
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
(cd app && ./gradlew nxPackAssets nxPackJni compileDebugJavaWithJavac \
    -PnxApp=peanuts -PnxAppId=arm32test -PnxGames=0100276009872000 \
    -PnxGenericHost=true -PnxArm32Pack=true -PnxArm32Source="$NXNATIVE_ROOT" \
    -PnxPackStage="$NX_PACK_STAGE")
```

The isolated build's single-folder Add game and on-device Prepare flows
check the newest version's process flags and program ID. A matching 32-bit
folder opens a separate code-only screen. The experiment supports
unpacked folders only. It does not create a library card, shaders, a save
or an ARM64 manifest. Both activities are internal and disabled in
standard builds. This path is for trusted local test inputs only.

On entry the screen checks the private selection off the UI thread.
The packer's read-only `--keep-code` path compares the selected dump,
program metadata and encoder with the verified package. A match enables
Test startup without translation or a slot change. A missing or invalid
selection leaves Test startup disabled. Prepare ARM32 code builds a
fresh package only on request. Rebuild ARM32 code remains available
after verification. Returning from the driver picker refreshes the
preference without rerunning the packer.

The two processes compare a SHA-256 token of the private record's pin.
The token cannot authorize a launch. The start process verifies the
private selection again and rejects a changed identity before JNI.
Identical content in another slot remains valid.

The screen opens PN's per-game GPU driver picker under the isolated app ID.
It refreshes the selected preference on return. No setting is copied from
another installation. The launcher uses GameActivity's GpuDriver.env
helper for the same title ID. Pool creation may start Vulkan. Check the
driver reported by the Vulkan device in the log to confirm the selection
took effect. Test Startup uses a SurfaceView. Without a compatible shader
library the window can present frames while draws are skipped.

After the code matches, **Prepare ARM32 shaders** runs the embedded
splitter, Vulkan translator and validator on the device. It scans the
selected main and the pin-checked private RomFS image in place. The
splitter uses a single process so its bounded file views stay local.
When no image exists it can scan a populated dump RomFS directory.
The scan builds its own temporary shader tables and requires every
shader it found to translate successfully.

Shader outputs live beside the code slots under
`shaders/v-<Vulkan chain>/{0,1}/`. The packer publishes the inactive
slot by replacing the shader directory's `current` record after validation.
The launcher checks the code token, image size and modification time,
library length, game ID, input digest, chains and ABI before passing the
absolute `DM_VK_SHLIB` path. The host takes its title ID from the verified
code pin. Code-only startup remains available. See `files/arm32-shaders.log`
and the shader directory's split, translate and validate logs for failures.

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
cmake -S app/host -B "$WORK/arm32-host" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=33 \
    -DNX_GENERIC_HOST=ON -DNX_ARM32_SOURCE="$NXNATIVE_ROOT"
cmake --build "$WORK/arm32-host" --target nxhost
sh engine/host/arm32/tests/runtime.sh "$NXNATIVE_ROOT"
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

### Host SDK overrides

The prepared Android build adapts the forced symbol lookup and typed
bridges from [nxnative](https://github.com/seedds/nxnative/commit/d52cce2c380506c83a76253458c83146afdce4b7)
(see LICENSE-nxnative). The build generates the allowlist from PN's own
HLE_FORCE declarations. A missing or changed signature stops generation.
The reviewed signatures include no-argument initializers and scalar
queries, plus the filesystem priority and access-log functions in
hle_fs.c. The latter use either no argument or one signed or unsigned
32-bit value in r0. A void function preserves the guest registers.
Callbacks, guest pointers, structures and floating-point arguments need
separate ARM32 ABI handling.

After the NSO linker validates and resolves symbols, the prepared host
replaces matching default-visible function slots in writable linked data
with guest trampoline addresses. This gives PN's swforce implementations
priority for those indirect calls even when the SDK defines the symbol.
The table of native function pointers belongs to one instance. Unbound
slots retain normal dispatch. Direct branches and the on-disk code cache
are unchanged. The initialization hooks use PN's existing host defaults.
Their execution does not demonstrate that later service calls work.

### Graphics bootstrap

The reviewed graphics aliases include the ARM32 form of
`nv::InitializeGraphics` with a 32-bit size. The host checks the entire
writable guest span before translating the pool pointer and widening the
length. SDK-dependent calls use the version in the active ARM32 SDK
module's read-only data. They leave the regular loader's version cache
unchanged.

The build derives NVN name slots from PN's `nvn/names.txt`. Both
`nvnBootstrapLoader` and `nvnDeviceGetProcAddress` use the native resolver.
The guest receives an address in the ARM32 trampoline range. Each host
instance retains its own native pointers. The bridge copies bounded names
before lookup and limits dispatch to typed adapters for device builder
setup, device initialization and finalization, property queries, origin
and depth settings, shader cache settings and the external debugger switch.
A known name may be looked up before its adapter exists. Calling such a
slot ends the test with a diagnostic naming the missing operation.

### Display and vertical sync

For the default display, PN supplies static display, layer and native
window objects. The ARM32 adapters keep those pointers on the host and
write a four-byte opaque token at each validated guest output address.
The adapter checks the parent token before opening a child object.

The prepared runtime resolves CreateSystemEvent and
GetWritableHandleOfSystemEvent in the guest SDK. It calls them with a
separate CPU context on the same guest thread, outside the instance lock.
The SDK owns the event layout. The host schedules a nominal 60 Hz signal
on the resulting handle pair. Wait and reset operations account for
elapsed ticks using the monotonic clock. Closing either endpoint cancels
the schedule. This startup timer runs independently of the panel.

### Memory pools

A copyable builder holds four guest words for device, storage, size and
flags. Initialization validates the guest storage against the writable
heap and reconstructs PN's native builder. Each live guest pool address
identifies one host allocation, up to 4096 per instance. The runtime
rejects conflicting heap changes and releases any outstanding pools
after workers stop, before discarding the guest mappings.

Map and GetBufferAddress translate PN's pointer back to the guest storage
base. The buffer address has a zero high word in r1. Future GPU command
adapters must translate guest buffer addresses before calling PN. Sparse
virtual pools and submission remain outside this subset. A successful
initialization can precede actual GPU memory placement.

### Sampler and texture descriptor pools

Both descriptor pool types retain a live host memory pool. The bridge
queries PN for each type's stride and maximum count, then checks the
guest offset and number of entries against the remaining storage.
Distinct objects may refer to shared storage. Each getter returns the
original guest address, offset or count. A parent cannot be finalized
with live children. Shutdown releases all descriptors first.

### Sampler creation and registration

The copyable builder stores a 32-bit device address and PN's scalar
sampler parameters. Setters operate on a temporary native builder.
Initialization and direct builder registration validate the device
address before reconstructing the native pointer. The floating-point
setters read s0 and s1 from the guest's saved q0 register.

The runtime validates a 96-byte sampler extent for SDK 1 through 10
and 48 bytes for newer SDKs, matching PN's initialization writes.
Registration checks the live sampler pool, slot range and sampler
magic. PN handles reserved slots and translates the pool ID. Sampler
getters, texture and image registration, and command submission still
require separate adapters.

Run these checks with a pinned source tree. Each runtime command runs a
focused test on Apple Silicon with the Android NDK configured. The tests
use substitute host functions for the graphics driver.

~~~sh
sh engine/host/arm32/tests/bridges.sh "$NXNATIVE_ROOT"
sh engine/host/arm32/tests/runtime.sh "$NXNATIVE_ROOT" --display
sh engine/host/arm32/tests/runtime.sh "$NXNATIVE_ROOT" --pools
sh engine/host/arm32/tests/runtime.sh "$NXNATIVE_ROOT" --descriptors
sh engine/host/arm32/tests/runtime.sh "$NXNATIVE_ROOT" --samplers
~~~

### Service manager startup

The experimental host supports ConnectToNamedPort (0x1f) for the service
manager (`sm:`). It reads the name byte by byte from a validated guest
range, with a 12-byte limit including NUL. The instance owns eight
session slots. Monotonic session handles are disjoint from thread
handles. CloseHandle releases a slot and invalidates its old handle.

SendSyncRequest (0x21) snapshots the calling thread's 256-byte TLS
message area. It handles RegisterClient with a PID descriptor, a
zero-capacity QueryPointerBufferSize reply, and HIPC Close. A closed
session remains allocated until CloseHandle. A registered manager
can return the logging service (`lm`) through GetService. OpenLogger
takes a PID descriptor and returns a separate logger. Each response
moves one guest handle to the client. Closing the parent has no effect
on the child. No guest log data is sent to host services.

The audio renderer manager (`audren:u`) supports plain and domain
sessions, shared work-buffer sizing, renderer controls and an emulated
stereo device. A renderer holds its own transfer-memory reference.
While started, its readable events tick every 5 ms. RequestUpdate
validates the outer buffers and every section size against the open
parameters before it writes the output. In PN builds the voices are
mixed by the host's shared CPU mixer (`../audren_mix.c`, also used by
`hle_audren_svc.c`) and played on the host's PCM output by a render
thread per renderer. Each wave buffer, ADPCM context and coefficient
address is checked once, when an update brings it, and must lie in the
heap, a pinned transfer, a moved stack or a loaded module's readable
segment. Otherwise the buffer is released unplayed. Before a heap
shrink, a permission change to none or a stack map/unmap, the memory
service drops every queued buffer in that range, so the render thread
never reads a page that is going away. Played samples and consumed
buffers come from what was rendered. Effects and splitters are not
mixed. `PN_A32_AUDIO=0` keeps the earlier silent voices, counted by the
clock. The `--audren` host test uses synthetic messages and requires
no game files.

The audio output manager (`audout:u`, `audout_ipc.inc`) lists one
output, `DeviceOut`, and opens streams of 48 kHz PCM16 with 1, 2 or 6
channels; any other rate or channel count is refused with an error.
Each stream plays on the host's PCM output. An appended buffer must lie
in readable guest memory (the same check as the mixer's) and hold whole
frames; its PCM is copied into a host block at once, so the output
never reads guest memory. A refused buffer is answered with an error,
and the guest thread goes on. A block the output has played releases
the game's buffer. The buffer event ticks every 5 ms while the stream
is started. Closing a stream closes its output. The `--audren` test
covers it too.

A registered manager can also return a filesystem proxy (`fsp-srv`).
It accepts SetCurrentProcess with a PID descriptor, in either plain or
domain mode. The PID is guest metadata and confers no host privileges.
Clones share the proxy, including initialization and domain object lifetime.
Each session has a distinct guest handle. GetGlobalAccessLogMode returns
the host default of zero. Unsupported operations leave TLS untouched.

### Read-only data storage

An initialized domain proxy can open the current program's data storage
(command 200) when the private build directory contains
`romfs/arm32.romfs` beside the code slots. The code directory remains
reserved for the packer. The optional file is opened read-only without following
symlinks. A mismatched or truncated header stops launch. A missing file
allows earlier code-only checks to run but leaves command 200 unsupported.
The experimental data image is staged separately from the executable.
The normal game build does not yet create it.

| Byte offset | Length | Little-endian contents |
| --- | --- | --- |
| 0 | 8 | PNROMFS1 in ASCII |
| 8 | 76 | Independent active code identity copied from the private record, excluding the slot byte |
| 84 | 4 | Zero |
| 88 | 8 | RomFS payload length |
| 96 | Remaining bytes | Updated RomFS data level, starting at the RomFS header |

Use the combined base and update through PN's direct reader. Keep the
section's integrity layers outside the payload. Verify source integrity
and the transfer digest before publishing to the private data directory. The
launch-time identity check binds the image to the code selection. It
does not hash the entire payload on each launch. The image is never
executable and contains private game data. Keep it outside the repository.

Each proxy supports eight live storage objects shared by its clones.
Object IDs are monotonic until the proxy is destroyed. IStorage GetSize
(command 4) returns the 64-bit length. Read (command 0) accepts a 64-bit
offset and length with one normal or nonsecure B descriptor, up to
128 MiB per RomFS read. Save-file IFile reads and writes have a separate
16 MiB limit per request. Both the source extent and the full writable
guest span must be valid. The descriptor cannot overlap the active IPC buffer.
A temporary buffer prevents partial writes if the source changes or
a read fails. Domain close invalidates the ID in all clones. The host
exposes no path, writable storage or save directory through this interface.

Other services and logger payload commands remain unsupported. They
reach the existing dispatch path without a fabricated reply. The
prepared launcher reports the endpoint and command when available,
without dumping the message or arbitrary strings.

Synthetic tests cover unaligned names, a string ending immediately
before an inaccessible page, slot exhaustion and reuse, stale handles,
malformed IPC, handle transfer and reply bounds, unsupported requests
and instance teardown. The ARM64 service tables are unchanged.

### Process information

GetInfo (SVC 0x29) takes the type in r1, handle in r2 and subtype in
r0 (low) and r3 (high). Success writes the value in r1 and r2. Errors
update only r0. The prepared host logs the first result per handled type,
without values. Unimplemented selectors still reach the normal unsupported
service path.

The instance lock protects four lazy RandomEntropy slots, populated from
the PN host source. Entropy and debugger queries take handle zero.
Current-process queries use the guest pseudo-handle and report guest
addresses, the host's supported cores and priorities, the application
pool, the validated program ID and available worker slots. The exception
context has a separate writable block after argv. Non-system totals are
available only when the program declares no system resource reservation.
Memory usage follows the experimental heap budget plus the current heap.
It does not model all Horizon kernel allocations.

The standalone test uses deterministic synthetic values. It checks both
halves of the subtype and output, repeat reads, isolation on reopen,
heap and thread changes, invalid handles, an unknown selector and the
distinct SVC 0x129.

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
module image sizes and the 1 MiB main stack. Released pages read as zero on regrowth. Up to 64
moves may coexist. A live move prevents shrinking through the source or
changing its permissions. The runtime checks ranges before computing host
pointers. A host protection failure that might leave a partial change
invalidates the instance.

Mappings and protection changes require complete native pages. A 16 KiB
host refuses a request that covers only part of a native page. The
synthetic runtime currently supports heap-to-stack moves and heap
permissions only. Memory attributes, general fault recovery, and full
process resource accounting remain outside this test.

### Guest thread queries and scheduling

Each guest thread owns a register context, a guarded stack and a TLS block.
The last 32-bit word of the 512-byte thread-local region initially points
to a zeroed current-thread object in that same guest TLS block. A guest
replacement of this pointer survives subsequent calls on the same thread.
Main calls start with fresh registers. Live workers retain their register
state, stack and TLS across calls. The initial handle (0x1001) and ID (0x51) follow PN's first
allocation in a private handle namespace. The current-thread alias
0xffff8000 resolves to the calling guest thread. The guest handle table is
private to each instance. Execution requires a priority from 0 to 63 and default core from
0 to 3 in NPDM META bytes 0x0e and 0x0f.

| SVC | Call | Input | Output |
| --- | --- | --- | --- |
| 0x0c | GetThreadPriority | Handle in r1 | Result in r0, priority in r1 |
| 0x0d | SetThreadPriority | Handle in r0, priority in r1 | Result in r0 |
| 0x0e | GetThreadCoreMask | Handle in r2 | Result in r0, ideal core in r1, affinity in r2 and r3 |
| 0x0f | SetThreadCoreMask | Handle in r0, ideal core in r1, affinity in r2 and r3 | Result in r0 |
| 0x10 | GetCurrentProcessorNumber | None | Guest core in r0 |
| 0x25 | GetThreadId | Handle in r1 | Result in r0, ID in r1 and r2 |

Paired registers hold the low word first. Invalid handles return 0xe401.
Queries clear their output values on error. Failed setters leave the target
unchanged. Priorities outside 0 to 63 return 0xe001. At wake or mutex handoff
the lowest numerical priority wins, with ties resolved in arrival order.
This includes changes made while a thread is waiting.

Each guest thread starts with one affinity bit. An explicit core must
belong to a nonempty mask of guest cores 0 to 3. Values -1 and -3 keep
the current core when eligible and otherwise select the lowest allowed core.
Value -2 resets both core and mask to the NPDM default. Invalid combinations
return 0xe201. These assignments are logical. The test host leaves Android
thread priorities and CPU affinity unchanged.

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
| 0x16 CloseHandle | Handle in r0 | Releases a thread, session, event endpoint or transfer handle. A running thread continues. |
| 0x18 WaitSynchronization | Timeout in r0 and r3, array address in r1, count in r2 | Returns Result in r0 and the first completed index in r1 on success. |
| 0x19 CancelSynchronization | Thread handle in r0 | Interrupts the current or next wait once. Sleep is independent. |

Wait accepts zero to 64 thread or readable event handles. The runtime checks the full guest
array against a module segment, the caller's stack or TLS, or accessible
heap and mapped pages before reading it. It retains the resolved targets while blocked. A zero timeout
polls and a negative timeout waits indefinitely. A zero count waits only
for cancellation or timeout. A slot can be reused after handle closure,
worker termination and release by the last waiter. Reuse clears private stacks and TLS and assigns a new handle and ID.
Mapped stacks retain their data for copy-back.

### Transfer memory and synchronization objects

The optional host adapts the ARM32 argument layouts from
[nxnative](https://github.com/seedds/nxnative/blob/main/dm/host/hle_arm32.c)
and PN's address arbitration and event semantics from hle_thread.c.
Handles and wait queues belong to a single guest instance.

| SVC | Guest arguments | Result |
| --- | --- | --- |
| 0x15 CreateTransferMemory | r1 page-aligned address, r2 length, r3 owner permission | r0 status, r1 handle |
| 0x34 WaitForAddress | r0 address, r1 mode, r2 value, r3 and r4 signed timeout in ns | Compare a 32-bit word and park if the condition holds. |
| 0x35 SignalToAddress | r0 address, r1 mode, r2 value, r3 signed wake count | Wake in priority order, then arrival order. Nonpositive counts wake all. |
| 0x45 CreateEvent | None | r0 status, r1 write handle, r2 read handle |
| 0x11 SignalEvent | r0 write handle | Set the signal and wake registered waiters. |
| 0x12 ClearEvent | r0 either endpoint | Clear the signal. |
| 0x17 ResetSignal | r0 read handle | Clear a set signal or report bad state. |

At most 32 transfer handles can pin disjoint writable heap spans. The
owner may retain read/write, read-only or no access. A change that revokes
access requires host page alignment and a main thread with no live workers.
Pinned pages cannot be relocated, reprotected or discarded by shrinking
the heap. Close restores the original read/write access. This covers
creation and lifetime only. Device-specific IPC consumers and mapping into
another process are separate work.

Up to 32 events can be live at once. A generation counter preserves a
wake when a signal is immediately cleared. Existing wait references
survive endpoint closure. Address waiting supports the SDK 8 less-than,
decrement-if-less-than and equal modes. Signals can wake directly or
conditionally update the word based on the registered waiter count.

### ARM32 mutexes and condition variables

| SVC | Guest registers | Behavior |
| --- | --- | --- |
| 0x1a ArbitrateLock | r0 owner, r1 mutex, r2 tag | Wait only if the word still contains that owner and the waiters bit. |
| 0x1b ArbitrateUnlock | r0 mutex | Transfer ownership to the next waiter or clear the word. |
| 0x1c WaitProcessWideKeyAtomic | r0 mutex, r1 condition key, r2 tag, r3 and r4 timeout in ns, low word first | Publish the key before releasing the mutex. A timeout leaves reacquisition to the caller. |
| 0x1d SignalProcessWideKey | r0 condition key, r1 signed count | Wake up to the count, or all for a nonpositive count. |

The runtime validates aligned writable guest words before changing either
word. Each instance orders waiters by guest priority and then arrival.
A signaled waiter takes a free mutex or joins its queue behind existing
waiters of the same priority. The owner tag uses bit 30 to indicate more
waiters. The implementation does not emulate kernel priority inheritance.
The standalone tests use a registration barrier to exercise an older lock
waiter, competing condition waiters, independent keys and teardown.

The standalone host uses monotonic time for waits and sleeps. It does not
model guest pause, deterministic timing or yield priority. Shutdown,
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
thor=engine/host/arm32/tests/thor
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

### SDK startup on the experimental ARM32 host

For a linked SDK title the start of the main module can contain metadata.
The host resolves functions by name and module while the linker tables are
available. It checks every required function and each nonzero DT_INIT
before invoking any of them. Each call starts with fresh registers on
the same guest main thread, retaining its TLS and the linked data.

The sequence follows the ARM64 host in `engine/host/main.c`.

1. Call the SDK's `_init_libc0`, `nnosInitialize` with the main handle and
   a null process argument area, then `_init_libc1` and `nninitInitializeSdkModule`.
2. Set argc and argv in the SDK using one guest string and a terminated
   32-bit pointer array in the auxiliary region.
3. Call the application's `nninitStartup`, then the SDK's `_init_libc2`.
4. Call DT_INIT in module order and enter the application's `nnMain`.

An unsupported service, a trap or a thread exit during initialization
stops startup. The prepared launcher logs each stage before entering it.
A stage label alone does not prove that it returned. The standalone
fixture without SDK exports uses an explicit A32 branch over MOD0.
Its launch transcript includes `[a32] startup direct`.

The standalone tests exercise the SDK sequence with synthetic NSOs,
including wrong-module and wrong-type symbols, missing entry points,
an initializer inside MOD0, early thread exit and repeated launch.
The test uses no application binaries. Rebuild the host and Android
packer libraries together after changing the shared linker.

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

### Movies (movie::Decoder)

The SDK's own `movie::Decoder` opens NVIDIA's hardware decoder (NvMMLite → NvRm → NvOs), and NvOs
aborts in its init check because the runtime never sets NVIDIA's stack up. `movie.c` serves the
decoder on the host instead, with the protocol of `../hle_movie.c`: at load, `movie_glue.inc`
points every GOT / PLT entry of a served `movie::Decoder` method at slots `0x9400 + method`.
Those slots run without the graphics lock, because a method runs the SDK's own Buffer, MediaData,
`nn::os::SignalEvent` and `malloc` as guest code on the calling thread. Packets are decoded inside
the call that queues them, on the host's codecs (`movie_codec_android.c`: H.264 and AAC on
MediaCodec, VP8 and VP9 on libvpx). Vorbis tracks and the native-texture mode are not served:
such a decoder fails each call with one log line. `DM_A32_MOVIE=0` turns the take-over off. The
test is `tests/runtime.sh <nxnative> --movie`.

A movie's sound goes to audout at the speaker's true 48 kHz, but the game feeds it by its own
frame clock: at 29.8 fps on the Thor's 59.60 Hz panel, Pikmin 3 Deluxe's opening fed it 0.7 %
short, the queue fell from 15 blocks to 2 over 77 s and the rest underran (choppy). Pacing on
the host's clock during the movie (`DM_VK_PACE_PANEL=0`) did not help: frames stayed 2 refreshes
each. audout now matches rates (`audout_rate.h`): the mean queued fill over a stream's appends 9
to 40 is its target, and below it the stream plays up to 1 % slower (above, up to 1 % faster),
resampled linearly and continuously across buffers; until a correction is needed buffers are
copied unchanged. `DM_A32_AOUT_RATE=0` turns it off. `--audren` simulates 200 s fed 0.7 % short:
572 underruns without it, none with it (settled 0.70 % slower).

An appended buffer whose data offset does not fit its capacity is played from its start: the
offset is not a real one. Pikmin 3 Deluxe's second movie sent 0x1d000000 in a 0x18000-byte
buffer, and its SDK aborts when audout refuses a buffer (a black screen).

### Buffer and pool records

`graphics.c` keeps a host record for each NVN object the game initializes, found by the stamp it
writes into the guest object (`{magic, 0, token}`) and by address buckets. Pikmin 3 Deluxe
(`0100F4C009322000`) taught these things about buffers:

- **It holds a great many.** Loading day 2 brought the records to 65,536, the old limit; the next
  `nvnBufferInitialize` returned 0, the game did not check and labelled the buffer, and the unknown
  object stopped the run (`invalid graphics arg slot 0x9086 last_nvn nvnBufferSetDebugLabel`).
  At 65,536 records, and again each time the count has doubled, `reclaim_dead_buffers` releases
  the records whose guest object lost its stamp (memory reused) and the detached ones; the hard
  limit is 1,048,576 live records. On the Thor every one of the 65,536 was still stamped.
- **It initializes a buffer over one it never finalized**, 4 bytes away (Alph's crash site). The
  old record's address is detached (`detach_abandoned_buffers`) instead of refusing the new one.
- **It initializes a buffer over a texture it dropped** and whose memory it reused (loading day 3:
  `overlap: texture … stamp gone`). A new buffer or texture detaches the address of any texture or
  buffer record under it whose stamp is gone (`detach_reused_objects`); one whose stamp is intact
  still refuses it.
- **It labels a buffer after its pool's finalize released it.** `nvnBufferSetDebugLabel` and
  `nvnTextureSetDebugLabel` on an object whose stamp shows that release are no-ops.
- **Every lookup must stay a hash.** With 65,536 records, a walk of every buffer record per
  initialize and of every pool per pool call took 35 % of the game's CPU (day 2 at 12.5 fps). Both
  now use the address buckets / pool hash; day 2 holds 29.8 fps.

An unknown buffer logs its guest words, stamp, the nearest records and the last 256 buffer events
at its address before the stop. `tests/runtime.sh <nxnative> --syncs` covers these cases.

### Screenshots (nn::album)

ARM32 mangles `size_t` as `j` where AArch64 has `m`, so the host's `SaveScreenshot` names never
matched and the game's camera fell through to an unknown service. `gen_bridges.py` lists both
ARM32 overloads (`EPKvjNS0_9ImageSize…`, with and without the orientation); at load, any
`nn::album` import still not bound is logged.

The host's album refuses every picture, and Pikmin 3 Deluxe then drops its camera photo (it is
not offered on the world map). On ARM32, `SaveScreenshot` with image size 0 (1280 x 720 RGBA)
now writes the picture as a PNG to `$HOME/album/<title>/` (`album_png.h`, stored deflate, no
zlib), never into the game's save folder, and returns success. Another size, a failed write or
`DM_A32_ALBUM=0` gets the old refusal. `tests/bridges.sh <nxnative>` reads the PNG back.

### Controller applet

The ARM32 screen (`Arm32StartActivity`) shows the launcher's Players window
(`dev.peanuts.controllers.JoinScreen`) while the host's join screen is open, polling
`Native.ctrlState`; Back, and a controller's B while nobody has joined, cancel it (the host takes B
only from player 1's controller). Before, a game that asks for players (Pikmin 3 Deluxe's Bingo
Battle: 2 to 2) waited for good with nothing on the screen. Seen on the Thor: the window shows over
the game and waits for L + R; B or Cancel returns to the game's menu.

### Pikmin 3 Deluxe on the Thor

Turnip T30: the opening, the intro movie, days 1 to 3 with their end-of-day saves, the camera and
Mission mode play; Continue loads the save. The game caps itself at 30 fps; with the panel pacer
(59.60 Hz) that is 29.8 fps, held through day 2 and 3 (one 33-minute run: mean 29.7, GPU under
10 ms a frame); busy areas earlier dipped to 25–28 fps on the CPU. The opening area's camera is
fixed by the game (the right stick works from the next area). Open: a photo is not offered on the world map. **Bingo Battle is not supported
yet**: it needs two controllers, and two-player play has not been tried on the ARM32 host.
