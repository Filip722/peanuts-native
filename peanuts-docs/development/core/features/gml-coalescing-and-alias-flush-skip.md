# Guest-Memory Range Coalescing and Single-Tenant Alias Flush Skip

Author: `davdxpx`
Status: Rust core module, C ABI, and unit tests implemented; C hot-path hookup and device measurements pending

## 1. Problem and Motivation

High-throughput replay paths submit frequent batches of dirty or mapped guest-memory ranges for cache maintenance, synchronization, and host-to-GPU upload tracking. Two related sources of redundant CPU and driver overhead appear across Android Vulkan drivers:

1. **Fragmented dirty and mapped intervals:** Repeated small writes (uniform updates, vertex streaming, descriptor patches) produce dozens or hundreds of overlapping, touching, or narrowly separated `[lo, hi)` byte ranges inside the same memory pool. Issuing one flush, barrier, or copy per interval multiplies driver call overhead and pollutes batch queues. Conversely, merging intervals blindly without a gap limit or maximum span cap drags untouched megabytes across cache maintenance or stalls frame pacing on one giant batch.
2. **Redundant alias flushes in single-tenant coherent mappings:** When a coherent guest-memory alias (`PlacedMap`, `ExportedAlias`, or `AhbAlias`) is held by exactly one active tenant whose generation stamp matches the buffer's last-synced generation and has no overlapping dirty range from another tenant, issuing a defensive alias flush adds pure overhead without improving memory visibility. However, skipping that flush when multiple tenants share the range, when generations drift, or when the device runs on `ShadowBufferPool` risks stale GPU reads and rendering corruption.

`crates/rt-memory/src/gml_coalesce.rs` isolates both decisions as small, pure, overflow-safe Rust helpers behind a panic-guarded C ABI in `engine/include/pn_memory.h`.

## 2. Design Goals and Non-Goals

Goals:

- Coalesce unsorted, overlapping, touching, and narrowly separated half-open intervals `[lo, hi)` into strictly sorted, disjoint, non-empty output ranges.
- Enforce configurable `max_gap_bytes` and `max_merged_bytes` caps without silently dropping or truncating any byte of an individual input interval.
- Handle edge cases near `u64::MAX` using `checked_add` and `saturating_sub` so malformed or boundary intervals never wrap or panic.
- Return `PnFlushDecision::Skip` only under the strict conjunction of single tenant, matching non-zero generation, zero cross-tenant dirty overlap, and a coherent memory strategy.
- Fail conservatively to `PnFlushDecision::Flush` for `ShadowBufferPool`, null pointers, uninitialized generations (`0`), multi-tenant aliases, or any panic across FFI.

Non-goals:

- Mutating the caller's input slice in place or issuing Vulkan commands directly.
- Tracking tenant lifetimes inside `gml_coalesce.rs` (callers supply `active_tenants`, `tenant_gen`, `buffer_gen`, and `cross_tenant_dirty_overlap` from their existing synchronization state).
- Replacing `guest::PnHoles` or `bss_fileback::HolePunchSweep`, which maintain persistent stateful tables with different merge and timestamp rules.

## 3. Range Coalescing Algorithm

### 3.1 Data Types and Defaults

| Type / Constant | Value / Fields | Meaning |
| :--- | :--- | :--- |
| `PnGmlRange` | `{ lo: u64, hi: u64 }` | Half-open byte interval `[lo, hi)`. Valid iff `lo < hi`. |
| `PnGmlCoalesceCfg` | `{ max_gap_bytes: u64, max_merged_bytes: u64 }` | Controls gap bridging and merged span cap. |
| `PN_MEM_GML_DEFAULT_MAX_GAP` | `0` | Merge touching or overlapping ranges only; never bridge gaps by default. |
| `PN_MEM_GML_DEFAULT_MAX_MERGED` | `16 << 20` (16 MiB) | Default cap on merged interval length (`0` disables cap). |

The default gap of `0` is intentionally conservative: bridging a non-zero gap touches bytes the caller did not explicitly mark dirty, so callers must opt into a positive `max_gap_bytes` (for example, one cache line or 4 KiB page) when the underlying operation tolerates padding.

### 3.2 Merge and Split Rules

```mermaid
flowchart TD
    In["Input slice of PnGmlRange"] --> Filter["Drop empty/inverted (lo >= hi)"]
    Filter --> Sort["Sort ascending by (lo, hi)"]
    Sort --> Next{"Next range r"}
    Next -->|r.hi <= cur.hi| Absorb["Absorb into cur (already covered)"]
    Next -->|r.hi > cur.hi| Check{"gap <= max_gap and (cap == 0 or span <= cap)"}
    Check -->|Yes| Merge["Extend cur.hi = r.hi"]
    Check -->|No| Emit["Emit cur; start next at [max(r.lo, cur.hi), r.hi)"]
    Absorb --> Next
    Merge --> Next
    Emit --> Next
    Next -->|End| Tail["Emit final cur"]
```

Three invariants always hold on the emitted slice:

1. **Strictly sorted and disjoint:** For every consecutive pair `(a, b)`, `a.lo < a.hi <= b.lo < b.hi`.
2. **Exact union coverage:** Every byte covered by at least one valid input interval is covered by exactly one output interval. When two overlapping intervals cannot merge because their combined span would exceed `max_merged_bytes`, emitting `cur` and starting the next interval at `max(r.lo, cur.hi)` splits off only the uncovered tail so no bytes are dropped and no overlap remains.
3. **No silent truncation:** A single input interval that already exceeds `max_merged_bytes` is preserved intact, and an interval completely contained inside it is absorbed cleanly without increasing its length.

All span and gap computations use `saturating_sub`, and `make_range(lo, len)` uses `checked_add` so boundary ranges ending at `u64::MAX` remain safe.

### 3.3 Concrete Coalescing Walkthrough

Suppose a caller configures `max_gap_bytes = 16` and `max_merged_bytes = 120` and submits:

1. `[0, 40)` and `[50, 100)`: gap is `10 <= 16`, candidate length is `100 <= 120`. Merged into `[0, 100)`.
2. `[0, 40)` and `[57, 100)`: gap is `17 > 16`. Kept separate as `[0, 40)` and `[57, 100)`.
3. `[0, 100)` and `[80, 150)`: gap is `0`, candidate length is `150 > 120`. Emits `[0, 100)` and trimmed tail `[100, 150)`, keeping disjointness and exact union byte count (`150`).
4. `[0, 500)` and `[100, 200)`: inner interval satisfies `r.hi <= cur.hi` (`200 <= 500`), so it is absorbed into `[0, 500)` without altering or truncating the caller's single large range.

## 4. Single-Tenant Alias Flush Skip Policy

`decide_alias_flush(input: &PnAliasFlushIn)` encodes the exact visibility condition required before skipping a host-side alias flush.

### 4.1 Decision Table

`PnFlushDecision` assigns `Flush = 0` and `Skip = 1`, so zero-initialized structs and fallback returns always pick the safe `Flush` path.

| `strategy` supports skip | `active_tenants` | `tenant_gen` / `buffer_gen` | `cross_tenant_dirty_overlap` | Decision |
| :--- | :--- | :--- | :--- | :--- |
| `true` (`PlacedMap`, `ExportedAlias`, `AhbAlias`) | `1` | Non-zero and equal | `false` | `PnFlushDecision::Skip` |
| `true` | `0` | Any | Any | `PnFlushDecision::Flush` |
| `true` | `>= 2` | Any | Any | `PnFlushDecision::Flush` |
| `true` | `1` | Either is `0` (unknown) | `false` | `PnFlushDecision::Flush` |
| `true` | `1` | `tenant_gen != buffer_gen` | `false` | `PnFlushDecision::Flush` |
| `true` | `1` | Non-zero and equal | `true` | `PnFlushDecision::Flush` |
| `false` (`ShadowBufferPool`) | Any | Any | Any | `PnFlushDecision::Flush` |

### 4.2 Why Generation `0` Forces a Flush

Generation `0` represents an uninitialized, reset, or unknown stamp across the runtime's resource lifetime helpers. Requiring `tenant_gen != 0 && tenant_gen == buffer_gen` prevents two freshly zeroed records from matching accidentally and skipping a required initial flush before the first real synchronization stamp has been assigned.

### 4.3 Multi-GPU Strategy Matrix

| Driver / Platform | Typical `PnMemChoice` | `strategy_supports_alias_flush_skip` | Behavior |
| :--- | :--- | :--- | :--- |
| Mali Stock (Arm / MediaTek) | `AhbAlias` or `ExportedAlias` | `true` | Skips redundant flush only for clean, single-tenant, matching-gen alias buffers |
| Adreno Turnip | `PlacedMap` | `true` | Eligible for single-tenant skip when no cross-tenant overlap exists |
| Adreno Stock (Qualcomm) | `ExportedAlias` or `PlacedMap` | `true` | Eligible for single-tenant skip under coherent fd alias or placed map |
| PanVK | `PlacedMap` | `true` | Eligible for single-tenant skip under coherent placed map |
| PowerVR | `ExportedAlias` or `ShadowBufferPool` | `true` on `ExportedAlias`, `false` on `ShadowBufferPool` | Conservative `Flush` whenever shadow pool fallback is active |
| Safe Fallback (`DM_VK_FORCE_SHADOW`) | `ShadowBufferPool` | `false` | Always returns `PnFlushDecision::Flush` |

## 5. Rust / C ABI Boundary

All C entry points live in `crates/rt-memory/src/ffi.rs` and are emitted into `engine/include/pn_memory.h` by `cbindgen` (parity checked by `abi_tests.rs::checked_in_header_matches_cbindgen`):

| Symbol | Signature | Null / Error Behavior |
| :--- | :--- | :--- |
| `pn_mem_gml_coalesce` | `(const PnGmlRange *input, size_t n, const PnGmlCoalesceCfg *cfg, PnGmlRange *out, size_t out_cap, size_t *total_out) -> size_t` | Null `input` or `n == 0` returns `0`; null `cfg` uses defaults; null `out` or `out_cap == 0` queries `*total_out` without copying |
| `pn_mem_gml_total_bytes` | `(const PnGmlRange *ranges, size_t n) -> uint64_t` | Returns `0` on null `ranges` or `n == 0` |
| `pn_mem_gml_strategy_supports_flush_skip` | `(PnMemChoice strategy) -> bool` | Pure match on `PnMemChoice` |
| `pn_mem_gml_decide_alias_flush` | `(const PnAliasFlushIn *input) -> PnFlushDecision` | Returns `PnFlushDecision_Flush` on null `input` or panic |

Every unsafe wrapper checks pointer nullability before slicing and executes inside `guard(...)` (`catch_unwind`). Neither helper acquires any global mutex or touches `getenv()`, making them safe to invoke from replay or upload threads without altering lock ordering.

## 6. Failure Modes and Guards

| Edge Case | Guard in `gml_coalesce.rs` | Result |
| :--- | :--- | :--- |
| Empty or inverted input range (`lo >= hi`) | Filtered before sort | Ignored cleanly; never emitted |
| Overflowing range constructor (`lo + len > u64::MAX`) | `make_range` uses `checked_add` | Returns `None` |
| Adjacent ranges ending at `u64::MAX` | `saturating_sub` for gap and span | Merged cleanly without wrap-around |
| Overlapping pair exceeding `max_merged_bytes` | Tail trimmed to `next.lo.max(cur.hi)` | Disjoint output, zero dropped bytes |
| Single interval exceeding `max_merged_bytes` | Preserved before pair comparison | Zero silent truncation |
| Uninitialized generation stamps (`0`) | Explicit `tenant_gen != 0` check | Returns `PnFlushDecision::Flush` |
| Cross-tenant dirty overlap | `!input.cross_tenant_dirty_overlap` | Returns `PnFlushDecision::Flush` |
| `ShadowBufferPool` fallback | `strategy_supports_alias_flush_skip` returns `false` | Always returns `PnFlushDecision::Flush` |
| Null `input` or `cfg` across C ABI | Checked before dereference in `ffi.rs` | `0` ranges or conservative `Flush` |

## 7. Integration Notes and Expected Impact

This module is landed with pure Rust logic, C ABI declarations, and unit tests, and is not yet wired into `engine/gfx/vk_android/` hot paths or proven on physical hardware. When hooked up in follow-up patches:

1. Upload and dirty-range flush loops can pass accumulated dirty intervals through `pn_mem_gml_coalesce` (using `total_out` for exact sizing or a fixed stack array) before issuing driver flush/copy commands.
2. Coherent alias sync paths can populate `PnAliasFlushIn` from the active tenant count, buffer/tenant generation counters, dirty overlap flag, and active `PnMemChoice`, skipping the redundant flush only when `pn_mem_gml_decide_alias_flush` returns `PnFlushDecision_Skip`.

### 7.1 Reference C Hook Shape

The two calls stay shallow and hold no extra mutexes inside `engine/gfx/vk_android/`:

```c
struct PnGmlCoalesceCfg cfg = {
    .max_gap_bytes = 4096,
    .max_merged_bytes = 16u << 20,
};
struct PnGmlRange merged[64];
size_t total = 0;
size_t n = pn_mem_gml_coalesce(raw, raw_n, &cfg, merged, 64, &total);
if (total > 64) {
    /* Optional heap fallback using total exact slots, or flush raw ranges in chunks. */
}
```

And at alias synchronization time before issuing a defensive flush:

```c
struct PnAliasFlushIn req = {
    .active_tenants = active_tenants,
    .tenant_gen = tenant_gen,
    .buffer_gen = buffer_gen,
    .cross_tenant_dirty_overlap = overlap != 0,
    .strategy = mem_choice,
};
if (pn_mem_gml_decide_alias_flush(&req) == PnFlushDecision_Skip) {
    return; /* single-tenant, matching non-zero gen, clean, coherent alias */
}
```

### 7.2 Expected Trade-offs

Once integrated, coalescing should cut redundant flush/barrier call counts on fragmented uniform and vertex update streams, and single-tenant alias flush skipping should remove unnecessary cache maintenance on coherent Mali (`AhbAlias` / `ExportedAlias`) and Adreno (`PlacedMap` / `ExportedAlias`) workloads while keeping `ShadowBufferPool` strictly synchronized.

| Cost Dimension | Coalescer (`pn_mem_gml_coalesce`) | Flush Skip Policy (`pn_mem_gml_decide_alias_flush`) |
| :--- | :--- | :--- |
| Locking | None (stateless pure function) | None (stateless pure function) |
| Heap allocation | Working copy sized to valid inputs | Zero allocation |
| Sorting cost | `O(n log n)` on dirty batch length | `O(1)` comparisons |
| Fallback when input is `NULL` | Returns `0` ranges, `*total_out = 0` | Returns `PnFlushDecision_Flush` |
| Environment switches | Zero `getenv()` calls | Zero `getenv()` calls |

Choosing `max_gap_bytes` involves a simple trade-off: `0` guarantees zero extra bytes touched during cache maintenance, while a small page-aligned gap (such as `4096`) can collapse neighboring sub-page writes into a single driver call when the target operation already operates at page granularity.

## 8. Verification

Unit and C ABI tests live in `crates/rt-memory/tests/gml_coalesce_tests.rs`:

- `coalesce_merges_overlapping_touching_and_ignores_invalid`: verifies sorting, deduplication, empty/inverted filtering, touching and overlapping merges, containment absorption, and total byte counts.
- `coalesce_respects_max_gap_and_max_merged_caps`: covers gap boundary (`16` vs `17`), overlapping cap split preserving exact union, single oversized range preservation, containment inside oversized range, and symmetric `can_merge`.
- `coalesce_handles_u64_max_without_overflow`: verifies defaults, `make_range` zero/overflow rejection, and merging intervals ending at `u64::MAX`.
- `alias_flush_skip_matrix_across_all_strategies`: exhaustively checks all four `PnMemChoice` variants against `active_tenants` (`0`, `1`, `2`), generation mismatch, generation `0`, and `cross_tenant_dirty_overlap`.
- `c_abi_null_safety_and_roundtrips`: covers null safety across all four `pn_mem_gml_*` functions, two-pass sizing, truncation reporting, and strategy/decision roundtrips.

`crates/rt-memory/tests/abi_tests.rs::checked_in_header_matches_cbindgen` confirms exact `cbindgen` header parity with LF endings.

## 9. Design Ownership

This module, its C ABI, its tests, and this document were designed and written by `davdxpx` for Peanuts Native.
