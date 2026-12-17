<!-- PEANUTS: Peanuts-only provisional profile; Mac and Android bring-up evidence and limits. -->
# It Takes Two (`010092A0172E4000`)

## Status

Switch 1.0.5 with the Full Game add-on reaches local split-screen co-op on AYN Thor. The fresh-save route starts at boot. Joining player two needs a separate controller or the host's player-two commands.

On dev `979be027` with this profile, the opening shed gave the following SurfaceFlinger presentation intervals during a recorded camera pan on Turnip 27.0.0-R2.

| Cap | Intervals | Median | Slowest | Mean fps |
|---|---:|---:|---:|---:|
| 30 | 368 | 33.328 ms | 33.342 ms | 30.0 |
| 60 | 708 | 16.666 ms | 33.338 ms | 56.2 |

Holding the right stick fully right for 12 seconds gave a 1.00 s camera rotation at both caps by video frame comparison. This checks camera speed only. At 60 the host changed Unreal’s game and render thread `rhi.SyncInterval` from 2 to 1.

## Tested on

AYN Thor, Snapdragon 8 Gen 2, Adreno 740, 12 GB, Android 13. In the [earlier Turnip 27.0.0-R2 run](https://github.com/igawa6/peanuts-native/pull/1301#issuecomment-7584614144), both players joined offline, pulled the breaker and installed two fuses. Cody freed the third fuse in the jar. The session lasted 30 min 33 s from first control, including time between inputs. PSS peaked at 3.54 GiB in the samples. A separate 24-second check at 60 fps gave a median 16.674 ms between presentations.

## Builds

The package and shader tables target 1.0.5 (v327680). The Linux builder uses the Oodle worker for the inline Unreal archives as specified in [pc_build.tsv](pc_build.tsv). A full scan took 45 s. A targeted scan using [shader_files.tsv](shader_files.tsv) read 1,650 of 236,361 archive members in 19 s. The four output tables matched byte for byte, with 32,102 shader keys.

## Local co-op check

[smoke.tsv](smoke.tsv) presses A at frame 1200 and leaves first-run decisions to the player. The fresh Turnip run reached frame 2399 at 105.51 s. Only the first press is replayed.

After setup choose Play Local. On a host with scripted player two, send `p2 on` then `p2 A~0.35` to join. Press A to start. At character select send `Left`, `p2 Right`, `A` and `p2 A` in order. After the intro, move both sticks independently in the shed.

## What it needs

| Setting | Where | Why |
|---|---|---|
| `mem_reserve 0x1028000000`, `mem_alias 0x1000000000` | [`game.tsv`](game.tsv) | `nninitStartup` reserves a 62 GB address region and `FMallocBinned3` takes 37 GB of it, so the bring-up uses a 64 GB alias. In the first 15 s the regions reach alias +62.06 GB (2026-11-29, rewrite `94bb71ce798a`). The heap check reported 0.01 GB. The Unreal cuts (`dm/tools/ue_malloc.py`, `dm/tools/ue_region.py`) give a smaller block on iOS |
| `sys_resource 0x5000000` | `game.tsv` | the NPDM declares 80 MB of system resource |
| `DM_CTL` `p2 on` / `p2 <keys>` / `p2 off` | `hle_hid.c` | connects player 2 with no physical controller and presses on that player's path, for the local co-op. A front end that reports its controllers again keeps the scripted player |

## Earlier 1.0.2 results

With both DLC, the original v131072 profile reached local co-op at 30 fps on the Mac host. Each controller moved only its own character. An Android pack (773 MB) builds from the decoded shaders. On an AYN Thor (Adreno 740, 16 GB, Android 13, the test app, Turnip T30, PurpleVK 26.3.0-devel) local co-op with two controllers works. A run on 2026-11-30 lasted about 80 minutes with no crash and held 60 fps, about 695 draws a frame. The phone gave the 64 GB alias for that run. On the phone's own Adreno driver (Qualcomm, driver `0x802a4035`, before 512.800) a short boot the same day reached the Unreal splash and then 60 fps at about 513 draws a frame, with no crash. That run was not played.

## Open

On Qualcomm system driver `0x802a4035` the menu was washed out and choosing Play Local crashed before player two joined. On dev `979be027`, `m_Free` called `release` in `hle_uemalloc.c:84` with an invalid pointer. The cause is unknown. Use Turnip for now.

On current Android, add the game with its 1.0.5 update and Full Game unlock and use Prepare on the phone. The 1.0.5 tests cover the opening only. The Mac results and the two-controller run above are specific to 1.0.2. The 90 and 120 fps measurements on [the other 1.0.2 profile](https://github.com/igawa6/peanuts-native/pull/3310) need separate verification on this build. iOS remains untested.
