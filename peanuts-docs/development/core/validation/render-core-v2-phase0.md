# Render Core v2 Phase 0: Capture/Replay on `ShadowBufferPool` and the Discard Census

Checked on 2026-12-16 on the Anbernic RG406V (`Mali-G57 MC4`, system driver `v1.r40p0`, `MaliStock` / `ShadowBufferPool`, `bcn=software`), test app `dev.peanuts.android.test` `0.3.0-core.1.5`. Captures and pictures are game data: they stayed on the device and in a local work folder.

## Capture and replay on `ShadowBufferPool` (task 0.T1)

### What could break

Capture and `nxreplay` were written for placed memory, where guest RAM is the GPU's memory. On `ShadowBufferPool` the GPU reads host-visible copies of the pools (`vka_shadow.c`), filled from guest RAM for pages the CPU wrote, and only copies and image write-backs (`vka_shadow_note_write`) go back to guest RAM.

| Assumption | Effect on `ShadowBufferPool` | Seen on the device |
|---|---|---|
| The replayer's pools are GPU-visible once added (`mtl_pool_add`) | Pools are placed lazily, when the game first takes a GPU address (`mtl_pool_need`, `hle_nvn.c`). The replayer never asked, so nothing was placed. This holds for every memory strategy, not only the shadow pool | Yes: every buffer, index, uniform and storage range "not in placed guest RAM", index draws skipped, GPU time 0.4-0.6 ms per frame. Fixed in `vka_replay.c` |
| Guest RAM holds what the GPU last wrote | Shader stores into buffers stay in the shadow copy; capture reads guest RAM | Not seen: "pool blocks after the frame" differ in 2-4 of 100,000+ blocks |
| A warm replay starts from the captured state | The restore writes guest RAM; the shadow takes it at the next sync of pages marked dirty | Not seen: all warm replays give the same digest |
| The live frame equals the captured inputs | Not shadow-specific | Open: see below |

Capture itself works: 7 captures, 0 addresses outside the pools, 0 textures not captured, 0.5-0.65 GB each, 1.2-1.4 s inside the frame.

### Replays (`nxreplay --warm 5 --repeat 3`, `DM_VK_GPU_FLOOR=100`)

| Capture | Before the fix | After the fix: pixels differing from the live frame | Digest over 15 replays | GPU ms, best of 5 warm per process | Spread |
|---|---|---|---|---|---|
| *Mario vs. Donkey Kong*, intro (`mvdk-40`) | exit 1, draws skipped | 377,145 (largest byte difference 13, the whole frame) | one digest | 5.96 / 5.99 / 6.44 | 8.0 % |
| *Super Mario Bros. Wonder*, title (`wonder-40`) | exit 1 | 146,737 (animated logo shine, background stripes) | one digest | 23.08 / 24.70 / 20.94 | 16.3 % |
| *Super Mario Bros. Wonder*, title (`wonder-75`) | exit 1 | 149,609 | one digest | 28.22 / 27.48 / 20.14 | 29.4 % |
| *Super Mario Odyssey*, intro (`smo-95`) | exit 1 | 1,223 (one 72x41 box) | one digest | 3.65 / 3.74 / 3.81 | 4.3 % |
| *Mario vs. Donkey Kong* (`census-mvdk`, with `OP_DISCARD` support) | - | 534,559 | one digest | 4.63 / 4.68 / 4.82 | 4.1 % |
| *Super Mario Bros. Wonder* (`census-wonder`, with `OP_DISCARD` support) | - | 174,999 | one digest | 26.01 / 23.17 / 35.74 | 48.3 % |

Spread = (max - min) / median of the per-process values. Every run exits 1 (`[RED] MISMATCH`). The 0.T1 exit check (exit 0 on 5 captures, GPU spread at most 3 %) is not met.

### Open

1. **The replay is stable but not the live frame.** The difference sits in content that moves from frame to frame (a video frame, an animated logo, a scrolling background). Next check: whether the CPU-written textures (`CAP_TK_CPU`, made again from the pools at replay) and the pool bytes are taken at the same moment as the GPU's inputs of the live frame; on the shadow pool the GPU's copy is synced later than the capture's snapshot.
2. **GPU time is not stable on this device.** The Mali clock follows load (no `VK_QCOM_queue_perf_hint`), and single warm replays range from 20 to 43 ms for the same frame. A 3 % gate needs a longer warm-up and the median instead of the best value, or a clock the replay can hold.
3. `submits CPU` reads 0.00-0.01 ms because recording runs on the worker thread; `DM_VK_WORKER=0` gives the recording time.
4. The generic host's `nxreplay` needs `DM_PROFILE_PATH`. The profile lives in the app's private folder, so a replay job copies it with `run-as` first.

## Discard and tiled cache census (task 0.M2)

`nvnCommandBufferDiscardColor` / `DiscardDepthStencil` are recorded as `OP_DISCARD` and `SetTiledCacheAction` as `OP_TILED_CACHE` (see [nvn-objects.md](../../../reference/nvn-objects.md)). The replay renders as before and prints `discard census per frame: ...` in its statistics window (every 300 frames) when a window has any.

### On the RG406V (this branch's test APK)

| Title | Scene | Frames | Discards per frame (colour / depth-stencil) | Tiled cache actions per frame |
|---|---|---|---|---|
| *Mario vs. Donkey Kong* | intro, title | 6,000 | 0 | 0 |
| *Super Mario Bros. Wonder* | title | 4,800 | 0 | 0 |
| *Super Mario Odyssey* | intro, title | 11,400 | 0 | 0 |

### From the repository's call counts (`games/*/usage.tsv`, whole route, counted when recorded)

| Title | `DiscardColor` / `DiscardDepthStencil` | `SetTiledCacheAction` per present | `SetTiledCacheTileSize` per present |
|---|---|---|---|
| *The Legend of Zelda: Breath of the Wild* | 0 | 5.46 (20,546 / 3,765) | 2.73 |
| *The Legend of Zelda: Tears of the Kingdom* | 0 | 1.37 (3,702 / 2,704) | 0.68 |
| *Hades*, *Pokemon Scarlet* | 0 | 0 | 0 |

No title with call counts discards. The census of the other route titles needs device runs of those titles.
