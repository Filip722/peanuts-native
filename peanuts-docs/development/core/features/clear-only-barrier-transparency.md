# Clear-Only Barrier Transparency

Author: `davdxpx` (clean-room implementation in `rt-rendergraph` and `vka_gbar.c`).

Status: Rust state machine, C ABI header, and one-shot `vka_gbar.c` hook are implemented and unit-tested. Caller wiring in `vka.h`, `vka_exec.c`, and `vka_draw.c` is queued as a follow-up integration step; on-device frame-time impact has not yet been measured on hardware.

## Problem and Motivation

Peanuts Native tracks two kinds of deferred barriers per Vulkan command buffer in `crates/rt-rendergraph/src/gbar.rs`:

1. Game barriers outside a draw pass (`DM_VK_BAR_NARROW`): when only compute dispatches and state changes were recorded since the last full barrier, an NVN barrier is held pending until the next command decides whether it can stay compute-to-compute (`Barrier::Narrow`), add indirect-command reads (`Barrier::Indirect`), or settle to every stage (`Barrier::Settle`).
2. Pass-end barriers under rule B3 (`DM_VK_RG_RULES`): a render pass's end barrier is held pending (`GameBarriers::end`) so that a following quiet draw pass (`Cmd::Begin { quiet: true }`) waits only with its fragment and attachment stages (`PN_RG_STAGE_3D_ONLY`), letting a tile-based GPU bin vertex work while prior passes finish. The deferred pre-fragment sources stay in `owed_end` until the next non-quiet command or pass end.

Previously, `vka_gbar.c` treated every `vkCmdBeginRendering`, `vkCmdBeginRenderPass`, `vkCmdClearColorImage`, and `vkCmdClearDepthStencilImage` call as `PN_RG_GBAR_C_BEGIN` or `PN_RG_GBAR_C_WORK`. On a command buffer that executes a pass containing only clears (no draws and no shader stages reading memory written by earlier pending dispatches or passes), that conservative classification caused two unnecessary costs:

- A pending game barrier between compute dispatches was prematurely promoted to `Barrier::Settle` (`ALL_COMMANDS` to `ALL_COMMANDS`), forcing the next dispatch to emit a full barrier or split a compute run in half.
- A pending rule B3 pass-end barrier was prematurely flushed as a full `STAGE_ALL` barrier, and `owed_end` was drained instead of staying deferred until the next real draw pass that reads attachment outputs or shader-written memory.

On tile-based deferred renderers (TBDR), unnecessary `ALL_COMMANDS` drains interrupt the overlap between tiling/binning (TA) and fragment shading (3D). Making clear-only passes transparent in the barrier tracker should preserve compute-to-compute narrowing and rule B3 pass-end overlap across interstitial clear-only passes, once the caller sites mark proven clear-only passes.

## Architecture and State Machine

`GameBarriers` maintains five orthogonal pieces of command-buffer state:

- `since`: `Nothing`, `Compute`, or `Other`, recording what ran since the last full or narrow barrier.
- `pending` and `bits`: whether a game barrier outside a pass is currently deferred, and the OR of its NVN order bits (such as `NVN_ORDER_INDIRECT_DATA`).
- `owed` and `owed_indirect`: whether a prior narrow compute barrier still owes a settle (or indirect-read coverage) to later non-compute work.
- `end`: an optional pending rule B3 pass-end `PnRgBarrier`.
- `owed_end`: pre-fragment source stages and accesses owed from an earlier narrowed quiet begin to the next pass end or non-quiet work.

`Cmd::ClearOnly` adds a pure pass-through transition in both `GameBarriers::cmd` and `GameBarriers::next`:

```mermaid
flowchart TD
    A["Command arrives at pn_rg_gbar_cmd"] --> B{"Command kind"}
    B -->|"Cmd::State"| S["Return None, keep all state"]
    B -->|"Cmd::ClearOnly"| C["Increment stats.clear_only<br/>Return None<br/>Keep since, pending, owed, bits, end, owed_end"]
    B -->|"Cmd::Begin { quiet: true }"| Q["If end pending: emit 3D-only barrier<br/>Move src into owed_end<br/>Set since = Other"]
    B -->|"Cmd::Begin { quiet: false } / Cmd::Work"| W["Flush end and owed_end to ALL_COMMANDS<br/>Settle pending or owed compute barrier<br/>Set since = Other"]
    B -->|"Cmd::Dispatch / DispatchIndirect"| D["Flush end and owed_end to ALL_COMMANDS<br/>Emit Narrow or Indirect if pending/owed<br/>Set since = Compute if Nothing"]
    B -->|"Cmd::Full"| F["Clear end, owed_end, pending, owed, bits<br/>Set since = Nothing"]
```

State preservation table for `Cmd::ClearOnly`:

| Field | Before `Cmd::ClearOnly` | After `Cmd::ClearOnly` |
| --- | --- | --- |
| `since` | `Nothing` / `Compute` / `Other` | Unchanged |
| `pending` | `false` / `true` | Unchanged |
| `bits` | Any NVN mask (e.g. `0x8`) | Unchanged |
| `owed` | `false` / `true` | Unchanged |
| `owed_indirect` | `false` / `true` | Unchanged |
| `end` | `None` / `Some(b)` | Unchanged |
| `owed_end` | `none()` / `b` | Unchanged |
| `stats.clear_only` | `N` | `N + 1` |
| Emitted barrier | n/a | `Barrier::None` / `None` |

### Why `Cmd::ClearOnly` Cannot Be Treated as `Cmd::State`

Although `Cmd::ClearOnly` has the same state-preservation transition as `Cmd::State`, giving it a distinct enum variant and C constant (`PN_RG_GBAR_C_CLEAR_ONLY = 8`) serves two engineering purposes:

1. **Observability:** `GameBarrierStats::clear_only` counts how many clear-only passes actually bypassed barrier settlement per frame, separating real clear-only transparency from ordinary dynamic-state calls in the 300-frame statistics line.
2. **Contract clarity:** callers explicitly assert that the pass contains no draws and no shader stages that consume pending writes. Keeping that invariant under its own variant prevents silent conflation with state-only calls during future refactors or exhaustive model checking.

## Rust and C ABI Boundary

All decision logic lives in `crates/rt-rendergraph/src/gbar.rs`. The checked-in header `engine/include/pn_rendergraph.h` is regenerated with `cbindgen` and verified by `crates/rt-rendergraph/tests/header.rs`.

Exported additions:

- `Cmd::ClearOnly` in Rust (`crates/rt-rendergraph/src/gbar.rs`).
- `#define PN_RG_GBAR_C_CLEAR_ONLY 8` in `engine/include/pn_rendergraph.h`.
- `uint64_t clear_only;` appended at the end of `PnRgGbarStats` (and mirrored in `GameBarrierStats`).
- `pn_rg_gbar_stats_line` appends `; clear-only transparent {:.1}` only when `clear_only` delta is non-zero, keeping existing log lines byte-identical when no clear-only pass is recorded.

The thin C hook in `engine/gfx/vk_android/vka_gbar.c` exposes a one-shot atomic setter:

```c
static _Atomic int g_clear_only;

void vka_gbar_clear_only(int on) {
    atomic_store_explicit(&g_clear_only, on ? 1 : 0, memory_order_relaxed);
}
```

Inside `pre(VkCommandBuffer cb, int kind)`:

```c
if (kind == PN_RG_GBAR_C_BEGIN) {
    if (atomic_exchange_explicit(&g_clear_only, 0, memory_order_relaxed))
        kind = PN_RG_GBAR_C_CLEAR_ONLY;
    else if (vka_rg_quiet())
        kind = PN_RG_GBAR_C_BEGIN_QUIET;
}
```

`vka_gbar_cb(VkCommandBuffer cb)` resets `g_clear_only` to `0` on every command-buffer switch so a pending hint can never leak across submissions or command-buffer parts. Because `atomic_exchange_explicit` consumes the flag on the very next pass begin, a caller that forgets to clear it cannot accidentally suppress barriers on subsequent draw passes.

### Integration Contract for Follow-Up Callers

Because `vka.h`, `vka_exec.c`, and `vka_draw.c` are outside this feature patch, the caller hookup is intentionally deferred:

1. Declare `void vka_gbar_clear_only(int on);` in `engine/gfx/vk_android/vka.h` beside `vka_gbar_pass_end`.
2. Call `vka_gbar_clear_only(1)` immediately before `vk.vkCmdBeginRendering` only at call sites where the pass is proven to emit zero draws and zero shader reads of pending writes (and where the cleared attachment does not race with an unordered prior pending write).
3. Do not blindly swap `g_vkCmdClearColorImage` or `g_vkCmdClearDepthStencilImage` to `PN_RG_GBAR_C_CLEAR_ONLY` inside `vka_gbar.c`. Those entry points can be invoked by the game immediately after a compute dispatch writing the same image; suppressing the pending barrier there would create a write-after-write hazard.

### Interaction with Command Encoding and Rule B3

When `vka_enc_install` and `vka_gbar_install` are stacked, `vka_gbar.c` sits on top of the command encoder (`vka_enc.c`) and intercepts calls on the replay thread before they enter the ring buffer. `g_clear_only` is read and cleared synchronously on the replay thread inside `pre()`, so no encoder-thread synchronization is needed.

If rule B3 leaves a pass-end barrier pending (`end_pending == true`), followed by a clear-only pass (`PN_RG_GBAR_C_CLEAR_ONLY`), followed by a quiet draw pass (`PN_RG_GBAR_C_BEGIN_QUIET`), the clear-only pass emits no barrier and leaves `end_pending` intact; the quiet draw pass then receives the `PN_RG_STAGE_3D_ONLY` barrier and moves the pre-fragment source stages into `owed_end`. If the clear-only pass is instead followed by a non-quiet draw pass, a dispatch, or command-buffer end (`vka_gbar_settle`), the pending barrier settles to `STAGE_ALL` as usual.

## Multi-GPU Matrix

The barrier tracker itself is hardware-independent; expected behavior per backend once callers mark proven clear-only passes is summarized below (all unmeasured on real hardware and stated as expectations with "should"):

| Backend / Architecture | Expected Behavior | Caveat / Risk |
| --- | --- | --- |
| Arm Mali Stock (TBDR) | Should avoid unnecessary TA/3D drains between render passes separated by an independent clear-only pass. | A wrongly marked clear targeting an image written by a pending pass would corrupt tile memory (WAW). |
| Arm Mali PanVK (TBDR) | Should preserve rule B3 overlap and compute-to-compute narrowing across clear-only passes. | Same WAW hazard rule applies; only mark passes proven independent of pending writes. |
| Qualcomm Adreno Turnip (TBDR / GMEM) | Should keep compute emitter runs narrowed (`Barrier::Narrow`) and avoid breaking binning overlap around clear-only passes. | Indirect dispatches still keep `NVN_ORDER_INDIRECT_DATA` in `bits`; Turnip requires the indirect-read barrier on the next indirect dispatch, which `Cmd::ClearOnly` preserves. |
| Qualcomm Adreno Stock (TBDR / GMEM) | Should reduce redundant `ALL_COMMANDS` flushes when rule B3 and `DM_VK_BAR_NARROW` are active. | Driver compiler/scheduler quirks mean on-device ABBA timing is required before claiming throughput gains. |
| Imagination PowerVR (TBDR) | Should avoid extra firmware sync fences across interstitial clear-only passes. | Needs validation that dynamic-rendering clear-only passes do not implicitly depend on prior pending compute writes. |
| Desktop / Immediate-Mode (RADV, NVK, etc.) | Should be functionally transparent and slightly lower CPU barrier-recording overhead. | Smaller GPU-side gain than on TBDR because immediate-mode GPUs do not flush tile buffers on `ALL_COMMANDS`. |

## Safety and Failure Modes

1. **Write-after-write (WAW) hazard on cleared target:** if a caller marks a pass as clear-only when the attachment being cleared was just written by a still-pending compute dispatch or pending pass-end barrier, skipping the barrier can allow the clear to execute before the prior write finishes, leaving stale pixels after the clear. Mitigation: callers must only call `vka_gbar_clear_only(1)` when the target is known disjoint from pending unordered writes, or after issuing an explicit targeted image barrier.
2. **Stale one-shot flag:** if a caller calls `vka_gbar_clear_only(1)` and returns early before calling `vkCmdBeginRendering` (for example on a failed `vka_view`), the flag remains set. Mitigation: `vka_gbar_cb` resets `g_clear_only` at every command-buffer switch, and future caller sites should call `vka_gbar_clear_only(1)` only after all early-return checks immediately before `vkCmdBeginRendering`.
3. **Wrong command buffer:** if `vkCmdBeginRendering` is called on a command buffer other than `g_tcb`, `pre()` returns early without consuming `g_clear_only`. Mitigation: only the replay thread marks `g_clear_only` right before issuing a command on `g_cb` (which equals `g_tcb`).
4. **Cross-pass owed barrier loss:** verified by unit tests that `Cmd::ClearOnly` never clears `owed`, `owed_indirect`, `bits`, `end`, or `owed_end`. The next real work command or `vka_gbar_settle` at command-buffer end still delivers the full barrier.
5. **Log format regression:** when `clear_only == 0`, `stats_line` emits the exact historical format string without the new suffix, so existing log parsers and tests remain unaffected.

### Interaction with Render Graph Shadow and Diagnostics

Because `Cmd::ClearOnly` executes strictly inside `gbar.rs` (command-buffer barrier coalescing), it does not alter the submission skeleton plan, watch sets, or render-target load/store decisions made in `plan.rs` and `graph.rs`. Diagnostics in `stats_line` report the per-frame count of transparent clear-only passes only once non-zero:

```text
game barriers outside a draw pass per frame: ...; clear-only transparent 2.0
```

When debugging a suspected ordering issue on device, disabling `DM_VK_BAR_NARROW=0` and clearing rule B3 (`DM_VK_RG_RULES=0`) bypasses deferred game barriers and pending pass-end barriers entirely, forcing immediate full barriers regardless of `Cmd::ClearOnly`.

## Step-by-Step Command Buffer Trace

Consider a typical mobile frame sequence containing a compute particle emitter run, a deferred render-pass end, an interstitial clear-only pass for a shadow or scratch target, and a quiet geometry pass:

| Step | Replay Call | `Cmd` | State Before (`since`, `pending`, `end`, `owed_end`) | Emitted Barrier | State After |
| --- | --- | --- | --- | --- | --- |
| 1 | Initial full barrier | `Full` | `(Other, false, None, none)` | (caller full) | `(Nothing, false, None, none)` |
| 2 | `vkCmdDispatch` (emitter 1) | `Dispatch` | `(Nothing, false, None, none)` | `None` | `(Compute, false, None, none)` |
| 3 | `OP_BARRIER` (`INDIRECT_DATA`) | `game(0x8, true)` | `(Compute, false, None, none)` | deferred | `(Compute, true/0x8, None, none)` |
| 4 | Clear-only pass (disjoint target) | `ClearOnly` | `(Compute, true/0x8, None, none)` | `None` | `(Compute, true/0x8, None, none)` |
| 5 | `vkCmdDispatch` (emitter 2) | `Dispatch` | `(Compute, true/0x8, None, none)` | `Narrow { indirect: true }` | `(Compute, false, None, none)` with `owed = true, owed_ind = true` |
| 6 | Clear-only pass (disjoint target) | `ClearOnly` | `(Compute, false, None, none)`, `owed = true` | `None` | `(Compute, false, None, none)`, `owed = true` |
| 7 | `vkCmdBeginRendering` (non-quiet) | `Begin { quiet: false }` | `(Compute, false, None, none)`, `owed = true` | `Settle` (`COMPUTE -> ALL`) | `(Other, false, None, none)` |
| 8 | `rp_end` (color + depth, no shader writes) | `pass_end(e, true)` | `(Other, false, None, none)` | deferred | `(Other, false, Some(e), none)` |
| 9 | Clear-only pass (disjoint target) | `ClearOnly` | `(Other, false, Some(e), none)` | `None` | `(Other, false, Some(e), none)` |
| 10 | `vkCmdBeginRendering` (quiet) | `Begin { quiet: true }` | `(Other, false, Some(e), none)` | `e.src -> 3D_ONLY` | `(Other, false, None, e.src)` |
| 11 | Clear-only pass (disjoint target) | `ClearOnly` | `(Other, false, None, e.src)` | `None` | `(Other, false, None, e.src)` |
| 12 | `vka_gbar_settle` (end of part) | `Work` | `(Other, false, None, e.src)` | `e.src -> ALL` | `(Other, false, None, none)` |

Without `Cmd::ClearOnly`, step 4 would have prematurely flushed the pending compute barrier to `ALL_COMMANDS`, step 6 would have settled `owed` before the draw pass, step 9 would have eliminated the rule B3 overlap at step 10, and step 11 would have drained `owed_end` ahead of step 12.

## Edge Cases and Design Rationale

1. **Indirect-command data bits:** when `game(NVN_ORDER_INDIRECT_DATA, true)` leaves `bits = 0x8` pending, a subsequent `ClearOnly` preserves `bits` intact. When the next `Dispatch` arrives, it still emits `Barrier::Narrow { indirect: true }` (`COMPUTE_SHADER | DRAW_INDIRECT`).
2. **Command-buffer boundaries:** when a submission splits into multiple Vulkan command buffers, `vka_gbar_settle` calls `pre(cb, PN_RG_GBAR_C_WORK)`, which flushes both pending game barriers and pending/owed pass-end barriers regardless of earlier `ClearOnly` passes. `vka_gbar_cb` then clears `g_clear_only` before recording begins on the next command buffer.
3. **Pass-end barriers after shader writes:** rule B3 never defers a pass-end barrier whose `src_stage` contains `STAGE_ALL` or `PN_RG_STAGE_ALL_GRAPHICS`. A `ClearOnly` pass after such a pass simply observes `end == None` and returns `None` without affecting `since`.
4. **Disabled narrow path (`DM_VK_BAR_NARROW=0`):** `game()` returns `false` and the caller emits a full barrier immediately. Even if `Cmd::ClearOnly` appears afterward, no deferred barrier exists to suppress, so behavior stays strictly conservative.
5. **Counters across `reset()`:** consistent with all other fields in `GameBarrierStats`, `stats.clear_only` persists across `pn_rg_gbar_reset` so the 300-frame summary reflects the full interval.
6. **Zero overhead when unused:** when no caller invokes `vka_gbar_clear_only(1)`, `atomic_exchange_explicit` is only reached on `PN_RG_GBAR_C_BEGIN` (once per render pass, not per draw) and returns `0`, keeping the fast path identical to the prior implementation.

## Relationship to Existing Barrier Controls

| Control / Rule | Interaction with `Cmd::ClearOnly` |
| --- | --- |
| `DM_VK_BAR_NARROW` | When `1`, pending compute barriers survive `ClearOnly`. When `0`, game barriers are emitted immediately as full barriers. |
| `DM_VK_BAR_SCOPED` | Governs host barrier classification (`HostBarrier::classify`) and whether rule B3 defers pass-end barriers. `ClearOnly` never invokes `HostBarrier::classify`. |
| `DM_VK_RG_RULES` (rule B3) | When enabled, pending and owed pass-end barriers survive `ClearOnly`. When disabled, `pass_end` emits immediately. |
| `vka_gbar_settle` | Always passes `PN_RG_GBAR_C_WORK`, so any state preserved across `ClearOnly` is flushed before `vkEndCommandBuffer`. |

## Verification and Tests

Unit tests live in `crates/rt-rendergraph/src/gbar.rs`:

- `clear_only_preserves_pending_pass_end_and_narrows_quiet_draw`: verifies `draw -> pass_end (deferred) -> clear-only -> quiet draw` emits `PN_RG_STAGE_3D_ONLY`, preserves `src_stage`, moves sources into `owed_end`, and increments `stats.pass_narrow` and `stats.clear_only`.
- `multiple_clear_only_passes_keep_game_barriers_pending_until_real_work`: verifies `dispatch -> game barrier (NVN_ORDER_INDIRECT_DATA) -> 4x clear-only -> dispatch` emits `Barrier::Narrow { indirect: true }`, then `2x clear-only -> work` settles `owed` exactly once.
- `clear_only_leaves_all_since_states_and_owed_pass_end_intact`: verifies `Since::Nothing`, `Since::Compute`, `Since::Other`, and `owed_end` survive `Cmd::ClearOnly` untouched and settle properly at the next real work command.
- `clear_only_c_abi_matches_and_reports_stats`: drives `pn_rg_gbar_reset`, `pn_rg_gbar_game`, `pn_rg_gbar_cmd(..., PN_RG_GBAR_C_CLEAR_ONLY, ...)`, `pn_rg_gbar_pass_end`, and `pn_rg_gbar_stats_line`, confirming exact C ABI parity and suffix formatting.
- Existing exhaustive checks (`every_sequence_of_up_to_seven_commands_keeps_nvns_order` and `every_short_sequence_of_passes_orders_each_pass_before_its_readers`) continue to pass.
- `crates/rt-rendergraph/tests/header.rs` (`checked_in_header_matches_cbindgen`) confirms `engine/include/pn_rendergraph.h` matches `cbindgen` output byte-for-byte.

### Commands Executed

```sh
cargo test --offline -p rt-rendergraph --lib gbar
cargo test --offline -p rt-rendergraph --test header
cargo fmt --check -p rt-rendergraph
```

### Not Yet Verified on Device

- No real-device ABBA frame-time or power measurements have been collected yet.
- Caller wiring in `vka.h`, `vka_exec.c`, and `vka_draw.c` is intentionally left for integration so the feature patch stays strictly scoped.

## Author

Implementation, C ABI binding, tests, and documentation: `davdxpx` (`GPL-3.0-only`).
