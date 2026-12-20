# Out-of-the-Box Auto-Adaptation Defaults

## Summary

Running Switch workloads reliably across diverse Android Vulkan drivers requires safe defaults when nothing is set in game options, `env.txt`, or per-game profiles. Three settings previously required manual `Extra Env` overrides on affected GPUs even though the hardware facts were already known at startup:

1. **`DM_VK_VMIRROR` tri-state auto:** Changed from a bare boolean (`false`) to a tri-state `AtomicI32` (`-1` auto, `0` force off, `1` force on) in [live.rs](../../../../crates/rt-config/src/live.rs) and wired in [vka_mem.c](../../../../engine/gfx/vk_android/vka_mem.c) through `pn_mem_switch_on(MEM_LIVE_I32(vmirror, -1), !V.sparse_buf)`. Devices without sparse buffer binding/residency automatically copy multi-run virtual-pool storage buffers into a mirror buffer instead of truncating them at the first run.
2. **`DM_VK_PSO_MISS_BUDGET_MS` default for older Qualcomm proprietary drivers:** In [defaults.rs](../../../../crates/rt-gpu-hal/src/defaults.rs), `pso_miss_frame_budget_ms` now defaults to `6` ms when `qcom_old && prewarm_threads == 0` (Qualcomm proprietary driver `512.x` before `512.800`), and `0` on every other backend.
3. **`DM_VK_UPLOAD_MT_BCN` generic BCn-fallback trigger:** In [hal.rs](../../../../crates/rt-gpu-hal/src/hal.rs), `upload_mt_bcn` now tracks `bcn_fallback` (`effective_bcn_mask != 0x7F`) rather than checking `backend == PnGpuBackend::MaliStock`. Any GPU missing one or more native BC1 to BC7 format families now uses upload helper threads to decode large BCn textures by default.

All three changes are generic driver-capability policies with no Title-ID special cases and zero `getenv()` calls in hot paths. Every explicit override (`0`, `1`, `-1`, or a numeric budget in ms) remains fully honored.

## Behavior and override rules

### 1. Virtual-pool SSBO mirror (`DM_VK_VMIRROR`)

An NVN virtual pool may back a single storage buffer range with several non-contiguous physical memory runs in arbitrary order. When the device supports sparse buffer binding and residency (`V.sparse_buf`), `vka_vwin_run` binds those pieces into one sparse `VkBuffer` with zero copies.

When `!V.sparse_buf` (for example, drivers lacking `sparseBinding`, `sparseResidencyBuffer`, or `VK_QUEUE_SPARSE_BINDING_BIT` on the replay queue), the previous default (`false`) truncated the buffer to its first physical run. Shaders walking data past the first run could read unmapped or unrelated memory and stall into `VK_ERROR_DEVICE_LOST` (`-13`).

- `DM_VK_VMIRROR` is now `AtomicI32` inside `PnLiveControls`, placed right after `draw_texture` alongside the other tri-state `AtomicI32` switches so `size_of::<PnLiveControls>()` remains `880` bytes.
- `-1` (default / unset): resolves to `!V.sparse_buf` on the replay thread.
- `0` (or `false`): forces mirroring off even when sparse buffers are unavailable.
- `1` (or `true`): forces mirroring on even when `V.sparse_buf` is set (useful when a sparse buffer refuses the guest memory type or when `DM_VK_VWIN=0`).

Automatic mirroring should prevent multi-run virtual-pool SSBO truncation and related `VK_ERROR_DEVICE_LOST` (`-13`) hangs on non-sparse drivers out of the box; device validation across affected non-sparse GPUs is pending.

### 2. Pipeline miss frame budget (`DM_VK_PSO_MISS_BUDGET_MS`)

On Qualcomm proprietary drivers older than `512.800` (`qcom_old`), `prewarm_threads` defaults to `0` to avoid driver compile crashes during startup prewarm. With `pso_miss_frame_budget_ms = 0`, any pipeline miss handed to background compilation was skipped until completion, leaving draws missing for extended stretches on older Adreno drivers.

- `backend_defaults` sets `pso_miss_frame_budget_ms = 6` when `qcom_old && prewarm_threads == 0`.
- All other backends (Qualcomm `512.800+`, Qualcomm `615+`, Turnip, Mali stock, PanVK, Xclipse, PowerVR, and generic fallback) keep `0`.
- `vka_draw.c` already checks `bc < 0 ? vka_hal_defaults()->pso_miss_frame_budget_ms : (uint32_t)bc`, so setting `DM_VK_PSO_MISS_BUDGET_MS=0` still disables the budget and any positive value overrides it.

This 6 ms default should reduce missing-draw flashes on older Qualcomm proprietary drivers without re-enabling startup prewarm crashes; on-device frame-time measurement is pending.

### 3. Multi-threaded BCn software decode (`DM_VK_UPLOAD_MT_BCN`)

Previously `evaluate_hal` enabled `upload_mt_bcn` only for `PnGpuBackend::MaliStock`. Other drivers lacking full native BC1 to BC7 support (such as PowerVR, Xclipse builds with partial BCn, or any device where `DM_VK_FORCE_BCN_FALLBACK` is enabled) fell back to decoding large BCn textures on the replay thread alone even when helper upload threads were available.

- `evaluate_hal` now sets `upload_mt_bcn = bcn_fallback`, which is `true` whenever `effective_bcn_mask != 0x7F` (`PN_BCN_MASK_ALL`).
- Devices with full native BCn (`effective_bcn_mask == 0x7F`) keep `upload_mt_bcn = false`.
- Explicit `DM_VK_UPLOAD_MT_BCN=0` forces single-threaded decode and `DM_VK_UPLOAD_MT_BCN=1` forces helper-thread decode via `pn_mem_switch_on`.

Previously measured on `MaliStock` (Mali-G57), offloading large BCn decode improved *Mario vs. Donkey Kong* from 44.3 to 47.5 fps (p99 61.9 to 50.3 ms). Non-Mali GPUs without full native BCn should see the same replay-thread relief; device measurements on PowerVR and partial-BCn Xclipse targets are pending.

## Effective defaults matrix

| Backend / Condition | `prewarm_threads` | `pso_miss_frame_budget_ms` | `upload_mt_bcn` (BCn full `0x7F`) | `upload_mt_bcn` (BCn missing or partial) | `vmirror` auto (`!V.sparse_buf`) |
|---|---:|---:|---|---|---|
| `TurnipAdreno` | `4` | `0` | `false` | `true` | `false` when sparse, `true` when non-sparse |
| `QualcommStock` (`< 512.800`) | `0` | `6` | `false` | `true` | `false` when sparse, `true` when non-sparse |
| `QualcommStock` (`>= 512.800`) | `4` | `0` | `false` | `true` | `false` when sparse, `true` when non-sparse |
| `MaliStock` | `4` | `0` | `false` | `true` | `false` when sparse, `true` when non-sparse |
| `MaliPanVk` | `4` | `0` | `false` | `true` | `false` when sparse, `true` when non-sparse |
| `XclipseRadv` | `4` | `0` | `false` | `true` | `false` when sparse, `true` when non-sparse |
| `PowerVr` | `4` | `0` | `false` | `true` | `false` when sparse, `true` when non-sparse |
| `GenericFallback` | `4` | `0` | `false` | `true` | `false` when sparse, `true` when non-sparse |

## Verification status

Host unit tests, `cbindgen` header parity checks (`pn_gpu_hal.h`, `pn_engine_config.h`), `cargo fmt`, `cargo clippy`, and repository guard scripts (`docs_style.py`, `check_no_new_c_subsystems.py`, `check_c_density.py`) cover these changes. Real-device re-runs for non-sparse `DM_VK_VMIRROR` auto, old Qualcomm `6` ms miss budgeting, and non-Mali `upload_mt_bcn` should be performed before claiming hardware-proven frame-time or crash gains.

## Back to feature index

- [Core Feature Engineering Docs](README.md)
