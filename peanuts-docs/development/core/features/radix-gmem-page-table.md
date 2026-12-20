# 3-Level `gmem_map` Radix Page Table

Author: `davdxpx`
Status: Rust core module, C ABI, and unit tests implemented; C hot-path hookup and device measurements pending

## 1. Problem and Motivation

Switch shaders that perform raw global memory loads and stores translate guest virtual addresses into Vulkan buffer device addresses (BDAs) through the `gmem_map` structure. As titles grow to reserve multi-gigabyte guest arenas with scattered holes, sparse virtual pools, and frequent partial unmaps, flat interval lists and linear scans introduce two recurring bottlenecks:

1. **Flat table rebuild and scan overhead:** Maintaining a single sorted array of guest-to-BDA segments works well when mappings stay small and static. When a title maps thousands of discontiguous 4 KiB to 64 KiB regions or punches holes inside active arenas, binary searches and array shifts scale poorly with fragment count, and GPU-side flat run buffers must be rebuilt whenever entries split or coalesce.
2. **Oversized or unsafe address inputs:** Shaders and host callers occasionally pass unmapped pointers, misaligned offsets, sentinel values, or 40+-bit tagged addresses into translation helpers. Without a strict upper bound and fallback sink address, a lookup can either wrap arithmetic, index out of range, or force a branch-heavy slow path on the host.

A 3-level (`9+9+9`) radix page table over the 39-bit Android virtual address space (`0..512 GiB`) resolves page-level translation in three fixed array lookups while allocating intermediate tables strictly on demand and reclaiming them automatically when ranges are unmapped.

## 2. Design Goals and Non-Goals

Goals:

- Cover the full 39-bit Android guest virtual address range (`0..512 GiB`) at 4 KiB page granularity (`12 + 9 + 9 + 9 = 39`).
- Guarantee constant-depth (`O(3)`) guest-to-BDA translation with zero heap allocations on lookup.
- Allocate level-1 (mid) and level-2 (leaf) tables lazily and prune empty tables immediately during `unmap_range`.
- Route every unmapped, misaligned, out-of-range, or 40+-bit lookup to `None` or a configurable non-panicking `sink_addr`.
- Export sorted, coalesced contiguous runs (`PnRadixRun`) so future GPU-side buffer builders can upload compact run tables without walking unallocated gaps.
- Expose a panic-guarded `#[repr(C)]` C ABI in `engine/include/pn_memory.h` backed by pure safe Rust (`crates/rt-memory/src/gmem_radix.rs`).

Non-goals:

- Replacing `guest::GuestMap` or `vka_mem.c` `g_pl` / `g_rw` locking in the same commit.
- Allowing zero as a valid mapped GPU BDA (`bda_base == 0` is reserved as invalid/unmapped).
- Supporting 48-bit virtual addresses inside the 3-level geometry (addresses at or above `512 GiB` fall back to `sink_addr`).

## 3. Address Geometry and Data Structure

A 39-bit guest virtual address splits into four fixed bit fields:

| Field | Bits | Width | Shift | Entries | Coverage per Entry |
| :--- | :--- | :--- | :--- | :--- | :--- |
| L0 index (root) | `[38:30]` | 9 bits | 30 | 512 | 1 GiB |
| L1 index (mid) | `[29:21]` | 9 bits | 21 | 512 | 2 MiB |
| L2 index (leaf) | `[20:12]` | 9 bits | 12 | 512 | 4 KiB |
| Page offset | `[11:0]` | 12 bits | 0 | N/A | 1 byte |

```mermaid
flowchart LR
    VA["39-bit Guest VA"] --> L0["L0: bits 38..30 (512 entries)"]
    L0 -->|Option Box MidTable| L1["L1: bits 29..21 (512 entries)"]
    L1 -->|Option Box LeafTable| L2["L2: bits 20..12 (512 entries)"]
    L2 -->|Option NonZeroU64| BDA["4 KiB-aligned GPU BDA"]
    L0 -.->|None / >= 512 GiB| Sink["sink_addr fallback"]
    L1 -.->|None| Sink
    L2 -.->|None / misaligned| Sink
```

### 3.1 Compact Node Representation

Each level holds exactly 512 slots (`PN_MEM_RADIX_ENTRIES = 512`):

- **Root (`GmemRadix::root`):** `Box<[Option<Box<MidTable>>; 512]>`. Keeping the root array boxed ensures the `GmemRadix` struct stays small on the stack (40 bytes: 5 x 8-byte fields for `root`, `sink_addr`, `mapped_pages`, `mid_tables`, and `leaf_tables`) while occupying 4 KiB on the heap (512 pointers on 64-bit targets).
- **Mid (`MidTable`):** `entries: [Option<Box<LeafTable>>; 512]` plus `allocated_leaves: u16`. Allocated lazily when the first page in a 1 GiB window is mapped.
- **Leaf (`LeafTable`):** `entries: [Option<NonZeroU64>; 512]` plus `mapped_pages: u16`. Using `Option<NonZeroU64>` provides niche optimization so each slot is exactly 8 bytes (identical to a raw `u64`), giving a 4 KiB entries array plus the 2-byte occupancy counter and 6 bytes of tail padding (`size_of::<LeafTable>() == 4104` bytes for 8-byte alignment).

Because `bda_base == 0` is rejected at `map_range` time, a valid mapped page can never collide with the empty slot sentinel.

### 3.2 Memory Accounting

`GmemRadix::stats()` reports four counters in `PnRadixStats`:

- `mapped_pages`: exact count of currently mapped 4 KiB pages (overlapping remaps overwrite slots in place without double counting).
- `mid_tables`: number of live level-1 tables.
- `leaf_tables`: number of live level-2 tables.
- `memory_bytes`: `size_of::<[Option<Box<MidTable>>; 512]>() + mid_tables * size_of::<MidTable>() + leaf_tables * size_of::<LeafTable>()`, accumulated with saturating arithmetic.

In practice, an empty table holds only the 4 KiB root array. Mapping a single contiguous 16 MiB pool allocates 1 mid table (~4 KiB) and 8 leaf tables (~32 KiB), roughly 40 KiB of metadata (under 0.25% overhead) while covering arbitrary hole splits inside that range.

## 4. Operations and Invariants

### 4.1 `map_range(guest_lo, guest_hi, bda_base)`

Before mutating any slot, `map_range` enforces five strict preconditions:

1. `guest_lo < guest_hi` (rejects empty and inverted intervals).
2. `guest_hi <= PN_MEM_RADIX_VA_LIMIT` (`512 GiB`, rejecting 40+-bit ranges and wrap-around).
3. Both `guest_lo` and `guest_hi` are 4 KiB page-aligned (`addr & 0xfff == 0`).
4. `bda_base != 0` and `bda_base` is 4 KiB page-aligned.
5. `bda_base.checked_add(guest_hi - guest_lo)` does not overflow `u64`.

If any check fails, `map_range` returns `false` without allocating tables or modifying existing mappings. Valid ranges advance leaf-slice by leaf-slice across 2 MiB and 1 GiB boundaries, replacing slots in place when overlapping an existing mapping.

### 4.2 `unmap_range(guest_lo, guest_hi)`

`unmap_range` validates `guest_lo < guest_hi`, `guest_hi <= PN_MEM_RADIX_VA_LIMIT`, and 4 KiB alignment on both endpoints; malformed inputs return `0` without mutation. While walking `[guest_lo, guest_hi)`:

- Missing L0 slots skip directly to the next 1 GiB boundary without allocating.
- Missing L1 slots skip directly to the next 2 MiB boundary without allocating.
- Mapped L2 slots are cleared with `.take()`, decrementing both `leaf.mapped_pages` and `self.mapped_pages`.
- When `leaf.mapped_pages` hits `0`, the leaf box is dropped immediately and `mid.allocated_leaves` decrements.
- When `mid.allocated_leaves` hits `0`, the mid box is dropped immediately and `self.mid_tables` decrements.

Unmapping a hole inside a mapped range naturally splits the range on subsequent flat-run exports, and unmapping an entire region returns metadata usage strictly back to the empty root baseline.

### 4.3 Lookup Variants and Sink Fallback

Two lookup granularities are provided, each with an `Option<u64>` and a `*_or_sink` variant:

- **`lookup(guest_addr)` / `lookup_or_sink(guest_addr)`:** Page-aligned translation. Any address that is `>= 512 GiB`, misaligned (`& 0xfff != 0`), or unmapped returns `None` (or `sink_addr`).
- **`lookup_byte(guest_addr)` / `lookup_byte_or_sink(guest_addr)`:** Byte-granular translation. Masks down to the 4 KiB page base, looks up the page BDA, and adds `(guest_addr & 0xfff)` with `checked_add`. Addresses `>= 512 GiB` or inside unmapped pages return `None` (or `sink_addr`).

The sink address is configurable at construction (`GmemRadix::new(sink_addr)`) and updatable at runtime (`set_sink_addr`), allowing the caller to point invalid translations at a dedicated zero-filled or guarded Vulkan scratch page.

### 4.4 `export_flat_runs(out)`

`export_flat_runs` walks only allocated L0, L1, and L2 tables in ascending guest address order and emits sorted, disjoint `PnRadixRun { guest_lo, guest_hi, bda_base }` records. Two adjacent mapped pages merge into a single run only when both conditions hold:

1. `run.guest_hi == page_guest` (no gap or hole between pages).
2. `run.bda_base.checked_add(run.guest_hi - run.guest_lo) == Some(page_bda)` (BDAs advance linearly by 4 KiB).

A remap that writes a discontinuous BDA into the middle of a range therefore exports cleanly as three separate runs (prefix, remapped middle, shifted suffix) with zero ambiguity.

## 5. Rust / C ABI Boundary

All C entry points live in `crates/rt-memory/src/ffi.rs` and are emitted into `engine/include/pn_memory.h` by `cbindgen` (parity verified by `abi_tests.rs::checked_in_header_matches_cbindgen`). The opaque `PnGmemRadix` handle wraps `RwLock<GmemRadix>` so concurrent lookup callers do not block one another while map and unmap operations serialize cleanly.

| Symbol | Signature | Null / Error Behavior |
| :--- | :--- | :--- |
| `pn_mem_radix_new` | `(uint64_t sink_addr) -> PnGmemRadix *` | Returns `NULL` only on panic |
| `pn_mem_radix_free` | `(PnGmemRadix *r) -> void` | Safe no-op on `NULL` |
| `pn_mem_radix_sink` | `(const PnGmemRadix *r) -> uint64_t` | Returns `0` on `NULL` |
| `pn_mem_radix_set_sink` | `(PnGmemRadix *r, uint64_t sink_addr) -> void` | Safe no-op on `NULL` |
| `pn_mem_radix_map` | `(PnGmemRadix *r, uint64_t guest_lo, uint64_t guest_hi, uint64_t bda_base) -> bool` | Returns `false` on `NULL` or invalid range |
| `pn_mem_radix_unmap` | `(PnGmemRadix *r, uint64_t guest_lo, uint64_t guest_hi) -> uint64_t` | Returns `0` on `NULL` or invalid range |
| `pn_mem_radix_lookup` | `(const PnGmemRadix *r, uint64_t guest_addr, uint64_t *out_bda) -> bool` | Returns `false` on `NULL`, miss, misaligned, or `>= 512 GiB` |
| `pn_mem_radix_lookup_or_sink` | `(const PnGmemRadix *r, uint64_t guest_addr) -> uint64_t` | Returns `0` on `NULL`; `sink_addr` on miss/invalid |
| `pn_mem_radix_lookup_byte` | `(const PnGmemRadix *r, uint64_t guest_addr, uint64_t *out_bda) -> bool` | Returns `false` on `NULL`, miss, or `>= 512 GiB` |
| `pn_mem_radix_lookup_byte_or_sink` | `(const PnGmemRadix *r, uint64_t guest_addr) -> uint64_t` | Returns `0` on `NULL`; `sink_addr` on miss/invalid |
| `pn_mem_radix_export_runs` | `(const PnGmemRadix *r, PnRadixRun *out, size_t out_cap, size_t *total_out) -> size_t` | `out == NULL` or `out_cap == 0` queries `*total_out` without copying |
| `pn_mem_radix_stats` | `(const PnGmemRadix *r, PnRadixStats *out) -> bool` | Returns `false` on `NULL` handle or `NULL` `out` |
| `pn_mem_radix_clear` | `(PnGmemRadix *r) -> void` | Safe no-op on `NULL` |

Every FFI wrapper runs inside `catch_unwind` via `radix_read` or `radix_write`, so a poisoned lock or unexpected panic never unwinds across the C boundary.

## 6. Multi-GPU Compatibility and Expected Impact

The radix table stores pure guest-to-BDA integer mappings and has no driver-specific branches. It works identically across every `PnMemChoice` backend:

| Driver / Platform | Active `PnMemChoice` | Role of `GmemRadix` |
| :--- | :--- | :--- |
| Mali Stock (Arm / MediaTek) | `AhbAlias` or `ExportedAlias` | Indexes mapped alias BDAs with sink fallback for unmapped shader reads |
| Adreno Turnip | `PlacedMap` | Tracks placed 4 KiB-aligned segments and exports compact runs for `gmem_map` |
| Adreno Stock (Qualcomm) | `ExportedAlias` or `PlacedMap` | Avoids oversized flat table rebuilds after hole splits |
| PanVK | `PlacedMap` | Prunes empty tables promptly when guest arenas unmap |
| PowerVR | `ExportedAlias` or `ShadowBufferPool` | Keeps lookup and export logic consistent when shadow BDAs remap |

Because this module is not yet wired into `engine/gfx/vk_android/vka_mem.c` or GPU-side `gmem_map` descriptors, no real-device benchmark numbers exist yet. Once connected, it should keep `gmem_map` translation time constant regardless of arena fragmentation and should eliminate accidental out-of-bounds BDA arithmetic on malformed shader pointers.

## 7. Failure Modes and Guards

| Edge Case | Guard in `gmem_radix.rs` | Observed Result |
| :--- | :--- | :--- |
| `guest_lo >= guest_hi` | `valid_range` check | Returns `false` / `0`; table untouched |
| Unaligned `guest_lo`, `guest_hi`, or `bda_base` | `is_page_aligned` mask check | Rejected without partial map |
| `bda_base == 0` | Explicit non-zero guard before loop | Rejected so `None` stays unambiguous |
| `bda_base + span` overflow | `checked_add(span)` | Rejected without wrap-around |
| `guest_addr >= 512 GiB` (40+-bit VA) | `guest_addr >= PN_MEM_RADIX_VA_LIMIT` | Returns `None` / `sink_addr` |
| Misaligned `lookup(addr)` | `is_page_aligned(guest_addr)` | Returns `None` / `sink_addr` |
| Overlapping remap | `Option::replace` checks previous state | Occupancy counter never double counts |
| Full table unmap across sparse gaps | Empty L0/L1 skip + zero-count pruning | Drops all mid/leaf boxes; returns `memory_bytes` to root baseline |
| `export_flat_runs` with truncated `out_cap` | Copies `total.min(out_cap)` and writes `total` to `*total_out` | Caller detects truncation and can resize |
| Null handle or null output pointer in C | Checked before dereference in `ffi.rs` | Returns safe sentinel (`false`, `0`) |

## 8. Integration Notes for Follow-Up Hookup

Future work connecting `GmemRadix` into the C Vulkan bridge can follow three minimal steps:

1. Allocate one `PnGmemRadix *` alongside `g_pl` in `vka_mem.c`, initialized with the dedicated sink buffer's BDA.
2. Mirror successful segment map, remap, and hole-punch/unmap transitions into `pn_mem_radix_map` and `pn_mem_radix_unmap` after the backing BDA is finalized.
3. Replace flat run scans for `gmem_map` rebuilds with the two-pass `pn_mem_radix_export_runs` query (`out = NULL` for count, then fill caller buffer).

Callers must hold consistent ordering if locking both `g_pl` and the radix handle, and must avoid invoking `pn_mem_radix_export_runs` while holding unrelated GPU submission locks.

## 9. Verification

Unit and C ABI tests live in `crates/rt-memory/tests/gmem_radix_tests.rs`:

- `geometry_matches_39_bit_va_space`: confirms page size (`4096`), fan-out (`512`), VA width (`39`), and upper bound (`512 GiB`).
- `map_lookup_unmap_and_table_pruning`: tests lazy allocation, page-aligned and byte-granular lookups, misaligned fallback to `sink_addr`, partial unmap, and full pruning back to root memory baseline.
- `rejects_malformed_out_of_range_and_40bit_addresses`: verifies empty/inverted/misaligned/zero-BDA/overflow/40+-bit rejection and mapping of the final valid page (`512 GiB - 4 KiB`).
- `overlapping_remap_hole_split_and_flat_run_export`: exercises 2 MiB leaf and 1 GiB mid boundary crossings, overlapping discontinuous remaps without double counting, hole splitting, and sorted flat run export.
- `unmap_spanning_unallocated_gaps_prunes_allocated_tables`: sweeps unmaps across unallocated 1 GiB gaps and verifies complete pruning.
- `c_abi_handles_nulls_and_roundtrips`: covers null safety across every `pn_mem_radix_*` export, two-pass run export sizing, truncation reporting, sink updates, stats, and cleanup.

`crates/rt-memory/tests/abi_tests.rs::checked_in_header_matches_cbindgen` confirms that `engine/include/pn_memory.h` matches fresh `cbindgen` output byte for byte with LF line endings.

## 10. Design Ownership

This module, its C ABI, its tests, and this document were designed and written by `davdxpx` for Peanuts Native.
