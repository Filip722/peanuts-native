# Big-Pool Bounds Table and Chunking Design

Author: `davdxpx`
Status: Tier-1 leaf-locked bounds table implemented and wired into `vka_mem.c`; caller registration in `nvn_buffer.c` and future Tier-2 `mdi_cpu` fallback planned

## 1. Problem and Motivation

Modern titles allocate large contiguous NVN memory pools ranging from tens of MiB to multiple GiB. On desktop GPUs, a single Vulkan allocation can back most of these pools directly. On Android devices, two ceilings break naive whole-pool promotion:

1. **Driver `maxMemoryAllocationSize` (`V.max_alloc`) and heap limits:** Some mobile Vulkan drivers reject allocations above a driver-specific cap (or report failures far below physical RAM when fragmented). Splitting a pool into chunks keeps every allocation inside `max_alloc`, while introducing the problem of avoiding unnecessary promotion of untouched chunks.
2. **Mali `AhbAlias` dmabuf and fd ceilings:** On Arm and MediaTek stock drivers using `AHardwareBuffer`-backed segments (`AhbAlias`), every large promotion consumes contiguous gralloc backing and file descriptors. Promoting an entire chunked big pool because an address lookup passed an unknown or conservative length (`len == 0`, `UINT64_MAX`, or an oversized span) defeats part placement and spikes RAM immediately.

The Tier-1 buffer bounds table solves the unknown-length lookup problem without GPU waits, without touching `g_pl` during lookup narrowing, and without risking lock inversion.

## 2. Two-Tier Architecture

Chunked big-pool handling is structured into two independent tiers:

| Tier | Scope | GPU Waits | Lock Scope | Status |
| :--- | :--- | :--- | :--- | :--- |
| **Tier 1 (this document)** | Leaf-locked `NVNbuffer` bounds index (`[lo, hi)`) that narrows unknown or oversized residency lookups before pool scanning | Zero GPU waits | Strict leaf `RwLock` (`BOUNDS`) | Implemented in `crates/rt-memory/src/bounds.rs` and wired into `vka_mem.c` |
| **Tier 2 (planned follow-up)** | Low-memory (`< 6 GiB`) `mdi_cpu` CPU-side fallback for multi-draw indirect commands spanning chunk boundaries without allocating a full joined segment | Optional / submission-boundary only | Replay thread only | Planned; outside W4B scope |

Separating Tier 1 from Tier 2 ensures that every device benefits immediately from lock-safe bounds narrowing with zero GPU synchronization cost, while keeping the more invasive multi-draw indirect CPU fallback isolated for low-memory validation.

## 3. Data Structure and Eviction Semantics

`BoundsTable` in `crates/rt-memory/src/bounds.rs` maintains three synchronized indices under one private `RwLock<Option<BoundsTable>>`:

- `by_handle: HashMap<u64, BoundEntry>` for O(1) lookup, replacement, and removal by opaque `NVNbuffer` handle.
- `by_start: BTreeMap<(u64, u64), u64>` mapping `(lo, handle) -> hi` for ordered range overlap queries and reverse-scan narrowing.
- `by_seq: BTreeMap<u64, u64>` mapping monotonic sequence number `seq -> handle` for deterministic oldest-first eviction when capacity is reached.

### 3.1 Bounded Capacity

The default capacity is `PN_MEM_BOUNDS_DEFAULT_CAP = 16_384` entries. When an insert arrives for a new handle while `len() >= cap`, the oldest entry (lowest `seq`) is evicted and `evictions` is incremented with saturating arithmetic. Replacing an existing handle removes the old entry first so updates never trigger spurious eviction.

With 16,384 entries, worst-case heap footprint stays comfortably under a couple of MiB even on 4 GiB phones, guaranteeing the bounds table itself cannot become a RAM leak during long play sessions with streaming buffer churn.

### 3.2 Narrowing Semantics and Tie-Breaking

Given `(addr, max_len, min_gen)`:

1. Compute `floor_lo = addr.saturating_sub(max_span)` so the reverse scan over `by_start` skips ranges that start too far before `addr`.
2. Ignore any entry with `hi <= addr`, `lo > addr`, or `entry.generation < min_gen` (stale handle rejection).
3. Among all valid covering entries, select the **tightest span** (`hi - lo`). When two entries share the exact same span, prefer the **newer sequence number** (`entry.seq > prev.seq`).
4. If `max_len > 0`, clamp the returned `hi` to `hi.min(addr.saturating_add(max_len))`. The lookup strictly narrows and never widens a caller's request.
5. Return `None` if no valid entry covers `addr`, so the caller cleanly falls back to its existing pool lookup behavior.

### 3.3 Invalid Input Guards

`BoundsTable::insert` rejects:

- `handle == 0` (null buffer handle).
- `len == 0` (empty range).
- `addr.checked_add(len).is_none()` (64-bit address wrap-around).

## 4. Strict Leaf-Lock Ordering

Deadlock freedom is enforced by construction: `BOUNDS` is a strict leaf lock.

```mermaid
flowchart LR
    Caller["Caller thread (pool_need / vka_mem_release / gpb_pool_del)"] --> Check{"Any host lock held?"}
    Check -->|No: g_pl, g_rw, g_pmu released| Bounds["BOUNDS RwLock (crates/rt-memory bounds.rs)"]
    Bounds --> Done["Immediate return (no callbacks, no Vulkan, no C calls)"]
    Check -->|Yes| Forbidden["FORBIDDEN: never call pn_mem_bounds_* under g_pl / g_rw / g_pmu"]
```

Rules obeyed in `engine/gfx/vk_android/vka_mem.c`:

- `pool_need()` calls `pn_mem_bounds_narrow()` at entry, before touching `g_pmu`, `g_pl`, or `g_rw`.
- `vka_mem_release()` calls `pn_mem_bounds_remove_range()` after `unplace_all(&v)` and `fb_gone()`, with all host locks released.
- `gpb_pool_del()` calls `pn_mem_bounds_remove_range()` after releasing `g_pmu`, `g_pl`, and `g_rw` on all three return paths (no segments, async give-back queued, synchronous give-back completed).
- `vka_mem_bounds_insert()` reads `g_lzgen` atomically with `memory_order_relaxed` and takes no host locks before calling `pn_mem_bounds_insert()`.

Because `BOUNDS` never invokes callbacks, never allocates Vulkan objects, and never acquires any other mutex, no lock-order cycle is possible.

## 5. Rust / C ABI Surface

All entry points are declared in `engine/include/pn_memory.h` (generated by `cbindgen`):

| Function | Signature | Behavior |
| :--- | :--- | :--- |
| `pn_mem_bounds_insert` | `(uint64_t handle, uint64_t addr, uint64_t len, uint64_t pool_base, uint64_t generation) -> bool` | Inserts or replaces bounds; returns `false` on invalid range or handle `0` |
| `pn_mem_bounds_remove` | `(uint64_t handle) -> bool` | Removes exact handle |
| `pn_mem_bounds_remove_range` | `(uint64_t lo, uint64_t hi) -> size_t` | Removes all entries overlapping `[lo, hi)` |
| `pn_mem_bounds_narrow` | `(uint64_t addr, uint64_t max_len, uint64_t min_gen, PnBoundHit *out) -> bool` | Read-locked lookup; writes `*out` when non-null; returns `false` on miss |
| `pn_mem_bounds_clear` | `() -> void` | Drops all entries while preserving eviction count |
| `pn_mem_bounds_len` | `() -> size_t` | Live entry count |
| `pn_mem_bounds_evictions` | `() -> uint64_t` | Cumulative oldest-first evictions |
| `pn_mem_bounds_should_chunk` | `(uint64_t pool_size, uint64_t max_alloc, uint64_t big_min) -> bool` | True when `pool_size > max_alloc` or `pool_size >= big_min` |

In `vka_mem.c`, three thin wrappers are exposed for buffer lifecycle callers:

- `vka_mem_bounds_insert(uint64_t handle, uint64_t addr, uint64_t len, uint64_t pool_base)`
- `vka_mem_bounds_remove(uint64_t handle)`
- `vka_mem_bounds_remove_range(uint64_t lo, uint64_t hi)`

## 6. Multi-GPU and Allocation Ceiling Interaction

| GPU / Driver | Strategy | Chunking Ceiling | Benefit of Tier-1 Narrowing |
| :--- | :--- | :--- | :--- |
| Mali Stock (Arm / MediaTek) | `AhbAlias` | Gralloc dmabuf count, fd limits, `max_alloc` | Prevents oversized residency asks from promoting extra 16 MiB gralloc chunks |
| Adreno Turnip | `PlacedMap` | `max_alloc` and `vm.max_map_count` | Keeps touched segments minimal and avoids spurious cross-chunk joins |
| Adreno Stock (Qualcomm) | `PlacedMap` or `ExportedAlias` | KGSL map count and `max_alloc` | Reduces KGSL map churn when large arenas hold many small buffers |
| PanVK | `PlacedMap` | `max_alloc` and DRM memory commitment | Limits committed pages to declared buffer bounds |
| PowerVR | `ExportedAlias` or `ShadowBufferPool` | `max_alloc` and host RAM | Avoids allocating unused shadow or exported ranges |

On every backend, `pool_need()` invokes `pn_mem_bounds_narrow()` only when `!len || len == UINT64_MAX || e - a > (1ull << 20)`, keeping the fast path for small explicit lookups completely free of any extra `RwLock` acquisition.

## 7. Future Tier-2 Design: `< 6 GiB` `mdi_cpu` Fallback

When a chunked pool contains an indirect draw buffer whose range crosses a chunk boundary, Tier 1 cannot merge two distinct `VkBuffer` objects. On devices with generous RAM (`>= 8 GiB`), `vka_mem_join_due()` joins the adjacent segments if they fit under `join_cap()` and `V.max_alloc`.

On `< 6 GiB` devices where temporarily holding both old and new allocations during a join could trigger `lmkd`, a future Tier-2 `mdi_cpu` fallback can:

1. Detect indirect draw arguments whose declared span crosses a chunk boundary while `ram_tier == LowMem`.
2. Read the small indirect draw structs directly on the CPU from guest memory (which remains readable across chunk boundaries).
3. Emit individual `vkCmdDrawIndexed` / `vkCmdDraw` commands without allocating a doubled join buffer or stalling the queue idle.

Tier 2 is deliberately out of scope here until Tier-1 bounds registration in `nvn_buffer.c` is active and profiled on hardware.

## 8. Integration Notes and Follow-Up Wiring

`engine/gfx/vk_android/vka_mem.c` already wires:

- Unknown/oversized lookup narrowing in `pool_need()`.
- Range invalidation in `vka_mem_release()` and `gpb_pool_del()`.
- Public `vka_mem_bounds_*` wrappers.

A small follow-up outside W4B file ownership can call `vka_mem_bounds_insert()` from `nvnBufferInitialize` and `vka_mem_bounds_remove()` from `nvnBufferFinalize` to populate live `NVNbuffer` bounds automatically. Even before that caller lands, all miss paths return `false` cleanly and preserve existing behavior with zero overhead on small lookups.

## 9. Failure Modes and Diagnostics

| Condition | Handling |
| :--- | :--- |
| Poisoned `BOUNDS` lock after panic | `catch_unwind` + `.ok()?` returns `false` / `0`; host falls back to normal pool scan |
| Null `out` pointer in `pn_mem_bounds_narrow` | Still returns `true`/`false` without dereferencing `out` |
| Stale buffer handle reused at new address | `insert()` removes old `(lo, handle)` entry before inserting new range |
| Pool finalized with live buffer entries | `vka_mem_release()` and `gpb_pool_del()` call `pn_mem_bounds_remove_range()` outside host locks |
| Capacity exhausted under streaming churn | Oldest entry evicted by `seq`; counter visible via `pn_mem_bounds_evictions()` |
| Entry with stale generation | Rejected when caller passes `min_gen > entry.generation` |

## 10. Verification and Tests

Tests in `crates/rt-memory/tests/bounds_tests.rs` cover:

- Rejecting invalid inputs (`handle == 0`, `len == 0`, address overflow).
- Basic insert, lookup, `max_len` clamping (never widening), miss tracking, and remove.
- Overlapping ranges selecting the tightest span, with newer `seq` breaking ties.
- Handle replacement removing the old address range cleanly.
- Stale generation rejection (`min_gen`) and overlapping `remove_range`.
- Bounded capacity enforcing oldest-first eviction and accurate eviction counters.
- `should_chunk_pool` threshold behavior across `max_alloc` and `big_min`.
- 6-thread concurrent insert / narrow / remove contention stress test through the C ABI, plus null `out` pointer safety.

Expected device impact (not yet proven on physical Android hardware):

- Once `nvnBufferInitialize` populates the bounds table, unknown or oversized residency lookups into chunked big pools should narrow to the active buffer's range and avoid unnecessary chunk promotions on both Mali `AhbAlias` and Adreno `PlacedMap` devices.
- Because the lookup path uses a read-biased strict leaf lock with no GPU waits and skips requests of 1 MiB or smaller with known lengths, hot-path draw overhead should remain negligible.

Run from `crates/`:

```sh
CARGO_BUILD_JOBS=4 cargo test --offline -p rt-memory
cargo fmt --check -p rt-memory
```

## 11. Concrete Walkthrough

Suppose a title creates a 2 GiB pool at `0x40_0000_0000` (chunked into 16 MiB granules) and initializes two buffers inside it:

- Buffer A (`handle = 0x101`): `[0x40_0200_0000, 0x40_0204_0000)` (256 KiB vertex buffer).
- Buffer B (`handle = 0x102`): `[0x40_0201_0000, 0x40_0201_8000)` (32 KiB uniform sub-buffer overlapping A).

1. `nvnBufferInitialize` calls `vka_mem_bounds_insert(0x101, 0x40_0200_0000, 0x40000, 0x40_0000_0000)` and `vka_mem_bounds_insert(0x102, 0x40_0201_0000, 0x8000, 0x40_0000_0000)`. Both take `BOUNDS` write lock briefly with no host locks held.
2. Later, an address lookup arrives at `pool_need(0x40_0201_1000, UINT64_MAX, ...)`.
3. Because `len == UINT64_MAX`, `pool_need()` queries `pn_mem_bounds_narrow(0x40_0201_1000, UINT64_MAX, 0, &bh)` before taking `g_pmu`, `g_pl`, or `g_rw`.
4. The reverse scan matches both Buffer A (span 256 KiB) and Buffer B (span 32 KiB), selects Buffer B as the tightest covering range, and returns `hi = 0x40_0201_8000` (`remaining = 28 KiB`).
5. `pool_need()` narrows `e` from `UINTPTR_MAX` to `0x40_0201_8000`. Instead of promoting the entire 2 GiB pool across 128 chunks, only the single 16 MiB granule containing `0x40_0201_0000` is materialized.
6. When the pool is later finalized or released, `gpb_pool_del()` / `vka_mem_release()` drops all host locks and calls `pn_mem_bounds_remove_range(0x40_0000_0000, 0x40_8000_0000)`, purging both entries so stale bounds can never survive across pool reuse.

## 12. Complexity and Memory Footprint

| Operation | Typical Time | Worst-Case Bound | Lock Held |
| :--- | :--- | :--- | :--- |
| `insert` | O(log N) | O(log N), 1 oldest eviction when full | `BOUNDS` write |
| `remove` | O(log N) | O(log N) | `BOUNDS` write |
| `remove_range` | O(log N + K) | K = overlapping entries removed | `BOUNDS` write |
| `narrow_lookup` | O(log N + overlap) | Pruned by `max_span` floor | `BOUNDS` read |
| `len` / `evictions` | O(1) | O(1) | `BOUNDS` read |

At `PN_MEM_BOUNDS_DEFAULT_CAP = 16_384`, steady-state memory usage stays tightly bounded by the fixed cap across `HashMap` and `BTreeMap` nodes (on the order of 2 MiB worst case).

## 13. Reference C Hook Shape

In `engine/gfx/vk_android/vka_mem.c` (`pool_need`):

```c
if (!len || len == UINT64_MAX || e - a > (1ull << 20)) {
    struct PnBoundHit bh;
    if (pn_mem_bounds_narrow((uint64_t)a, len, 0, &bh)
        && bh.lo <= (uint64_t)a && bh.hi > (uint64_t)a
        && (uintptr_t)bh.hi < e)
        e = (uintptr_t)bh.hi;   // strict leaf lock: narrow without widening
}
```

Every `pn_mem_bounds_remove_range()` call executes strictly after `g_pmu`, `g_pl`, and `g_rw` are unlocked.

## 14. Design Ownership

This design and implementation are authored by `davdxpx` for Peanuts Native, built natively inside `crates/rt-memory` with strict leaf-lock isolation from `g_pl`, `g_rw`, and `g_pmu`.
