# Sparse Module `.bss` File-Backing and Aged Hole-Punching

Author: `davdxpx`
Status: Policy, aged sweep tracker, `vkfb_free_bytes()`, `plat_bss_fileback()`, and `loader.c` hook implemented; aged sweep caller hookup for pool/alias unmaps planned

## 1. Problem and Motivation

Large Switch titles can ship modules with tens or hundreds of MiB of `.bss` (zero-initialized static data). On Android phones with 4 GiB to 6 GiB of physical RAM, keeping large cold `.bss` regions in private anonymous memory creates heavy pressure:

- Once touched, private anonymous pages cannot be dropped cleanly by the Linux kernel. Under memory pressure they are compressed into zram, which typically retains a substantial fraction in RAM and consumes CPU cycles during compression and decompression.
- On devices already near Android's `lmkd` threshold, a single large module `.bss` segment can push RSS past the kill ceiling before gameplay stabilizes.

Backing eligible `.bss` regions with clean pages from an unlinked flash file allows the kernel to evict untouched or cold pages directly from the page cache and fault them back from storage on demand, reclaiming physical RAM without relying on zram.

## 2. The Android `memfd_create` Trap

A common mistake on Linux and Android is assuming `memfd_create` provides disk-backed reclaimable memory. **It does not.**

| Backing Mechanism | Actual Kernel Backing on Android | Reclaim Behavior Under Pressure | Suitable for Giant `.bss`? |
| :--- | :--- | :--- | :--- |
| `MAP_PRIVATE \| MAP_ANONYMOUS` | RAM / zram | Compressed into zram; partial RAM kept | Default fallback only |
| `memfd_create` + `MAP_SHARED` | `shmem` / tmpfs (RAM / zram) | Still lives in RAM or zram; zero true flash reclaim | **NO (never use for giant `.bss`)** |
| Unlinked flash file (`O_TMPFILE` or immediate `unlink`) + `MAP_SHARED` | App cache filesystem (e.g., `f2fs` / `ext4` on UFS/eMMC) | Clean file pages dropped outright; faulted back from flash | **Yes** |

Note that `plat_mem_reserve_shared()` in `engine/host/plat/plat_android.c` uses `memfd_create` exclusively for small executable hook-module arenas that need a second writable alias (`svcMapProcessMemory`). Module `.bss` file-backing in `plat_bss_fileback()` **never** uses `memfd_create`; it opens an unlinked flash file in `TMPDIR` using `O_TMPFILE` (with `mkostemp` plus immediate `unlink` fallback if the filesystem refuses `O_TMPFILE`).

## 3. Architecture and Data Flow

```mermaid
flowchart TD
    Loader["loader.c map_image (patch_off < 0, !g_arena_shared, !m->nro)"] --> Hook["plat_bss_fileback(base + fl, key_page_off - fl)"]
    Hook --> CheckAlign{"4 KiB aligned and TMPDIR set?"}
    CheckAlign -->|No| Fallback["Keep private anonymous zero pages"]
    CheckAlign -->|Yes| Stat["statvfs(TMPDIR) -> free_bytes + /proc/meminfo -> ram_mb"]
    Stat --> Policy["pn_mem_bss_should_fileback(len, ram_mb, free_bytes, dirty_est)"]
    Policy -->|TooSmall / HighRam / DiskUnknown / LowDisk| Fallback
    Policy -->|Allow| Open["open(TMPDIR, O_TMPFILE) or mkostemp + unlink"]
    Open -->|Fail| Fallback
    Open --> Reserve["fallocate(fd, 0, 0, len)"]
    Reserve -->|ENOSPC / EOPNOTSUPP| CloseFallback["close(fd); keep anonymous mapping"]
    Reserve -->|OK| Map["mmap(NULL, len, MAP_SHARED, fd, 0) -> mremap(MREMAP_FIXED, addr)"]
    Map -->|Fail| Recover["Restore anonymous map if ENOMEM; close(fd)"]
    Map -->|OK| Done["close(fd); kernel holds unlinked flash inode"]
```

## 4. `SIGBUS` Prevention via Flash Headroom Guard

Mapping a file with `MAP_SHARED` introduces a critical hazard on mobile devices: if a thread writes into a hole of a sparse file whose filesystem runs out of free blocks at page-fault time, Linux delivers **`SIGBUS`** directly to the writing thread, crashing the process immediately.

Two independent layers prevent `SIGBUS`:

1. **Upfront policy headroom check (`should_fileback_bss` in `crates/rt-memory/src/bss_fileback.rs`):**
   - Rejects regions smaller than `PN_MEM_BSS_MIN_BYTES` (`32 MiB`).
   - Rejects devices at or above `PN_MEM_BSS_RAM_CEIL_MB` (`9 GiB`) so high-RAM devices keep `.bss` in fast anonymous memory by default.
   - Fails closed (`DiskUnknown`) whenever `free_disk_bytes == 0` (for example, `statvfs` failure or missing `TMPDIR`).
   - Computes `headroom = free_disk_bytes.saturating_sub(dirty_est_bytes).saturating_sub(PN_MEM_BSS_DISK_RESERVE)` where `PN_MEM_BSS_DISK_RESERVE` is `512 MiB`.
   - Allows file-backing only when `headroom >= size_bytes`.
2. **Upfront extent reservation (`fallocate(fd, 0, 0, len)` in `plat_android.c`):**
   - Reserves unwritten extents on flash at map time without writing zeros.
   - If the filesystem runs out of space or does not support `fallocate`, the error is caught cleanly, `fd` is closed, and `.bss` remains on anonymous memory with zero risk of a later `SIGBUS`.

## 5. Aged Alias Hole-Punching (Flash Wear Protection)

When a file-backed alias or pool range is unmapped, calling `fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, off, len)` immediately returns those blocks to the filesystem. However, rapid unmap/remap churn during scene streaming would hammer flash metadata and accelerate UFS/eMMC wear.

`HolePunchSweep` in `crates/rt-memory/src/bss_fileback.rs` addresses this with a 10-second default idle window (`PN_MEM_BSS_PUNCH_AGE_MS = 10_000`):

- **Coalescing on unmap:** `record_unmap(off, len, now_ms)` merges touching or overlapping pending holes into a single sorted disjoint range and refreshes its timestamp to `now_ms`.
- **Instant cancellation on remap:** `cancel_remap(off, len)` removes, trims, or splits pending holes before the age window elapses, eliminating unnecessary flash punches during thrashing cycles.
- **Wrap-around safe aging:** `drain_aged(now_ms, out)` computes `elapsed = now_ms.wrapping_sub(e.unmapped_ms)` and drains only entries where `elapsed >= age_ms && elapsed < (1 << 63)`. This remains exact across `u64::MAX -> 0` rollovers and ignores slightly skewed future timestamps.
- **Bounded capacity:** At `PN_MEM_BSS_SWEEP_DEFAULT_CAP = 4096` entries, new disjoint unmaps past the cap are counted in `dropped()` without unbounded heap growth. Dropping a punch affects temporary disk usage only, never data correctness.
- **Overflow re-queueing in C ABI:** If a C caller passes an `out_cap` smaller than the number of aged ranges, `pn_mem_bss_drain_aged()` puts unreturned entries back into the sweep tracker with an immediately-eligible timestamp so no range is silently lost.

All file offsets and lengths use Android's **4 KiB page size** (`PN_MEM_BSS_PAGE = 4096`).

## 6. Rust / C ABI Surface

Declared in `engine/include/pn_memory.h` (generated by `cbindgen`):

| Symbol | Signature | Behavior |
| :--- | :--- | :--- |
| `pn_mem_bss_eval` | `(uint64_t size_bytes, uint64_t mem_total_mb, uint64_t free_disk_bytes, uint64_t dirty_est_bytes) -> PnBssDecision` | Returns structured reason (`Allow`, `TooSmall`, `HighRam`, `LowDisk`, `DiskUnknown`) |
| `pn_mem_bss_should_fileback` | `(uint64_t size_bytes, uint64_t mem_total_mb, uint64_t free_disk_bytes, uint64_t dirty_est_bytes) -> bool` | True only when `Allow` |
| `pn_mem_bss_record_unmap` | `(uint64_t off, uint64_t len, uint64_t now_ms) -> bool` | Coalesces and queues range for aged hole-punching |
| `pn_mem_bss_cancel_remap` | `(uint64_t off, uint64_t len) -> uint64_t` | Removes/trims/splits overlapping holes; returns cancelled bytes |
| `pn_mem_bss_drain_aged` | `(uint64_t now_ms, PnPunchRange *out, size_t out_cap) -> size_t` | Drains up to `out_cap` aged ranges; re-queues overflow |
| `pn_mem_bss_pending_bytes` | `() -> uint64_t` | Total bytes pending punch |
| `pn_mem_bss_set_age_ms` | `(uint64_t age_ms) -> void` | Overrides the default 10,000 ms idle age |

In `engine/gfx/vk_android/vka_fileback.h` (kept standalone POSIX C for `t_android_fileback.c`), `vkfb_free_bytes(const char *dir)` wraps `statvfs` and returns `0` on failure.

## 7. Multi-GPU and OS Matrix

| Platform / Driver | Strategy | `.bss` Backing Behavior | Hole-Punch Support |
| :--- | :--- | :--- | :--- |
| Android 13+ Mali Stock | `AhbAlias` | Unlinked flash file when `< 9 GiB` RAM, `>= 32 MiB` `.bss`, and flash headroom passes | `f2fs` / `ext4` support `FALLOC_FL_PUNCH_HOLE \| FALLOC_FL_KEEP_SIZE` |
| Android 13+ Adreno Turnip | `PlacedMap` | Same flash-backed policy (independent of GPU driver) | `f2fs` / `ext4` |
| Android 13+ Adreno Stock | `PlacedMap` / `ExportedAlias` | Same flash-backed policy | `f2fs` / `ext4` |
| Android 13+ PanVK / PowerVR | `PlacedMap` / `ShadowBufferPool` | Same flash-backed policy | `f2fs` / `ext4` |
| Shared hook-module arena (`g_arena_shared`) | Any | Skipped (`loader.c` preserves `memfd` shared executable arena) | Not applicable |
| NRO modules (`m->nro != 0`) | Any | Skipped in initial hook (keeps reloadable NRO layout unchanged) | Not applicable |
| Non-Android hosts (iOS / Linux desktop) | Any | Weak symbol `plat_bss_fileback` is absent; stays anonymous | Not applicable |
| Builds without `PN_HAS_RT_MEMORY` | Any | `plat_bss_fileback()` returns `0`; stays anonymous | Not applicable |

## 8. Failure Modes and Safe Fallbacks

| Failure | Result |
| :--- | :--- |
| `TMPDIR` unset or empty | Returns `0`; `.bss` stays anonymous |
| `statvfs` fails | `free_bytes = 0` -> `DiskUnknown` -> returns `0`; `.bss` stays anonymous |
| Free flash below `size + dirty_est + 512 MiB` | `LowDisk` -> returns `0`; `.bss` stays anonymous |
| `O_TMPFILE` unsupported on filesystem | Falls back to `mkostemp` + immediate `unlink` (still never `memfd_create`) |
| `fallocate` returns `ENOSPC` or `EOPNOTSUPP` | Closes `fd`, returns `0`; `.bss` stays anonymous |
| Initial `mmap(NULL, ...)` fails | Target `addr` was never touched; closes `fd`, returns `0` |
| `mremap(..., MREMAP_FIXED, addr)` fails | Unmaps `tmp`; if `msync` reports `ENOMEM`, immediately restores anonymous `PROT_READ \| PROT_WRITE` mapping at `addr` |
| Misaligned `addr` or `len` (not 4 KiB multiple) | Returns `0`; `.bss` stays anonymous |
| `key_page_off <= file_image_len` | `loader.c` skips hook entirely (key page and `back_off` patch areas are never touched) |

## 9. Atomic Range Placement in `loader.c`

When `m->patch_off < 0`, `loader.c` validates that both `m->file_image_len` and `m->key_page_off` are 16 KiB aligned (a multiple of the 4 KiB Android page size). Immediately after `m->base = a + pre;` and before `memcpy` or `install_key_page`, the range `[m->base + fl, m->base + m->key_page_off)` contains only untouched zero anonymous pages.

Calling `plat_bss_fileback(m->base + fl, m->key_page_off - fl)` at that exact point ensures:

- Executable text, read-only data, initialized data, and patch areas are never moved to the file.
- `key_page_off` (installed read-only by `install_key_page()`) is excluded from the file-backed range.
- `back_off` / `back_len` (when present) lie past `key_page_off` and are excluded.
- Because `mremap` runs before guest threads exist, no concurrent writer fault can race with the swap.

## 10. Reference C Implementation Sketch

In `engine/host/plat/plat_android.c`:

```c
int fd = open(dir, O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
if (fd < 0) {
    char p[512];
    if (snprintf(p, sizeof p, "%s/pn_bss_XXXXXX", dir) >= (int)sizeof p) return 0;
    fd = mkostemp(p, O_CLOEXEC);
    if (fd < 0) return 0;
    unlink(p);
}
if (fallocate(fd, 0, 0, (off_t)len)) { close(fd); return 0; }
void *tmp = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
if (tmp == MAP_FAILED) { close(fd); return 0; }
void *moved = mremap(tmp, len, len, MREMAP_MAYMOVE | MREMAP_FIXED, addr);
```

Notice there is no call to `memfd_create`, no named file left in `TMPDIR`, and the file descriptor is closed immediately after `mremap` completes.

## 11. Verification and Tests

Tests in `crates/rt-memory/tests/bss_fileback_tests.rs` verify:

- Size threshold boundary (`min - 4096` and `min - 1` rejected).
- RAM ceiling (`>= 9 GiB` rejected, unknown `0` allowed when disk headroom suffices).
- Unknown free flash (`0`) failing closed (`DiskUnknown`).
- Exact headroom boundary with `dirty_est_bytes` and `512 MiB` safety reserve, plus `u64::MAX` saturation.
- Aged sweep respecting the exact 10,000 ms boundary.
- Rapid unmap/remap coalescing, timestamp refresh, middle-range splitting, and full cancellation with zero punched bytes.
- Wrap-around safe timestamp math across `u64::MAX -> 0` and rejection of past-relative jitter timestamps.
- Bounded tracker capacity (`dropped()` counter) and rejection of zero/overflow ranges.
- C-ABI null pointer safety and overflow re-queueing when `out_cap < aged_count`.

Expected device impact (not yet proven on physical Android hardware):

- On 4 GiB to 6 GiB phones running games with large module `.bss` (`>= 32 MiB`), clean flash-backed pages should be droppable under memory pressure instead of pinning RAM or zram.
- On devices with tight free storage (`< size + 512 MiB`), the headroom guard should cleanly keep `.bss` anonymous and prevent `SIGBUS`.
- On streaming workloads with rapid unmap/remap cycles, the 10-second aged sweep should avoid unnecessary flash hole-punch traffic once wired into pool/alias unmap paths.

Run from `crates/`:

```sh
CARGO_BUILD_JOBS=4 cargo test --offline -p rt-memory
cargo fmt --check -p rt-memory
```

## 12. Concrete Walkthrough

Consider a 5.5 GiB Android phone with 8 GiB free in `TMPDIR` loading a main module with 96 MiB of `.bss`:

1. `loader.c` maps the module arena and validates `file_image_len` and `key_page_off` (both 16 KiB aligned, divisible by Android's 4 KiB page size).
2. `plat_bss_fileback(base + fl, 96 MiB)` reads `TMPDIR`, calls `statvfs` (`free_bytes = 8 GiB`), reads `MemTotal` (`ram_mb = 5632`), and calls `pn_mem_bss_should_fileback(96 MiB, 5632, 8 GiB, 0)`.
3. Headroom is `8 GiB - 0 - 512 MiB = 7.5 GiB >= 96 MiB`, so the policy returns `Allow`.
4. `plat_android.c` opens an unlinked file in `TMPDIR` (`O_TMPFILE`, never `memfd_create`), reserves 96 MiB of unwritten extents with `fallocate`, maps it at a scratch address, moves it over `base + fl` with `mremap(MREMAP_FIXED)`, and closes `fd`.
5. During gameplay, untouched or cold `.bss` pages stay clean and droppable under RAM pressure rather than pinning zram.
6. If the same phone instead had only 400 MiB free in `TMPDIR`, `headroom` saturates to `0 < 96 MiB`, `pn_mem_bss_should_fileback` returns `false` (`LowDisk`), and the module keeps private anonymous pages with zero `SIGBUS` risk.

## 13. Policy Constants Reference

| Constant | Value | Purpose |
| :--- | :--- | :--- |
| `PN_MEM_BSS_PAGE` | `4096` (4 KiB) | Android page alignment for offsets and lengths |
| `PN_MEM_BSS_MIN_BYTES` | `32 << 20` (32 MiB) | Minimum `.bss` size worth file-backing |
| `PN_MEM_BSS_RAM_CEIL_MB` | `9 * 1024` (9 GiB) | RAM ceiling above which `.bss` stays anonymous |
| `PN_MEM_BSS_DISK_RESERVE` | `512 << 20` (512 MiB) | Flash safety reserve preventing ENOSPC and `SIGBUS` |
| `PN_MEM_BSS_PUNCH_AGE_MS` | `10_000` (10 s) | Idle delay before punching unmapped alias holes |
| `PN_MEM_BSS_SWEEP_DEFAULT_CAP` | `4096` | Bounded entry cap for `HolePunchSweep` |

## 14. Follow-Up Aged Sweep Wiring

A small follow-up patch can wire `pn_mem_bss_record_unmap()`, `pn_mem_bss_cancel_remap()`, and `pn_mem_bss_drain_aged()` into `vka_mem.c`'s periodic file-back maintenance tick:

1. Call `pn_mem_bss_record_unmap(off, len, now_ms)` when a reusable file-backed alias range is released.
2. Call `pn_mem_bss_cancel_remap(off, len)` if that range is re-allocated before 10 s elapse.
3. Periodically drain aged ranges with `pn_mem_bss_drain_aged(now_ms, buf, cap)` and call `vkfb_punch(fd, buf[i].off, buf[i].len)`.

## 15. Design Ownership

This design and implementation are authored by `davdxpx` for Peanuts Native, built natively across `crates/rt-memory`, `engine/host/plat/plat_android.c`, `engine/host/loader.c`, and `engine/gfx/vk_android/vka_fileback.h`.
