# It Takes Two (`010092A0172E4000`)

Updates 1.0.2 (v131072) and 1.0.5 (v327680) over the base game. The game uses Unreal Engine 4 with Nintendo's NVN RHI. Modules
`main`, `subsdk0` (NintendoSDK movie library) and `sdk`. The RomFS is one 10 GB Unreal pak,
`Nuts/Content/Paks/Nuts-Switch.pak`, whose index holds no shader code archive: the shaders are
inline in the cooked packages (Oodle) beside `Engine/GlobalShaderCache-GLSL_SWITCH.bin`.

## Status

Playable on Android with Turnip. Update 1.0.2 boots from the library into the game with sound and player
control, and the player's 816 s run at the 120 cap found no problem to report. The default cap is
60 fps; 90 and 120 are offered, and 120 was measured (below): the frame time p50 is 8.33 ms where
the phone keeps up, and the run averaged 87.7 fps over 816 s. The profile started as the working
[nx2android port](https://github.com/GJR787878/nx2android-it-takes-two), whose runs are kept below
as the history of the same device.

## Tested on

### Android: OPPO OPD2409, Turnip "Gen8 V39-patched"

Adreno 830v1 (Snapdragon 8 Elite), 15.1 GiB RAM, Android 17 (SDK 37), 144 Hz panel; driver Turnip
Gen8 V39-patched, Mesa 27.0.0-devel (git-2648b2059f), Vulkan 1.4.367 (the Qualcomm system driver
did not run). Build `main=c4067e8cb3258656d8e9b448ee31aa38`, app 1.3.16.

| Run | Cap | Windows | p50 | p95 | GPU p50 | fps median |
|---|---|---|---|---|---|---|
| 2026-12-16, one run, caps switched from the panel | 30 | 26 | 33.33 ms | 36.81 ms | 12.59 ms | 29.9 |
| same run | 60 | 15 | 16.67 ms | 18.28 ms | 8.10 ms | 59.7 |
| same run | 90 | 26 | 11.11 ms | 12.21 ms | 7.67 ms | 89.3 |
| same run | 120 | 40 | 8.34 ms | 10.22 ms | 6.63 ms | 115.8 |

One 518 s run, 107 five-second windows, the cap changed live from the panel between them (the log's
`main: frame limit N fps` lines mark each). Every cap held its own frame time (1/30, 1/60, 1/90 and
about 1/120 s), with no `held at 30 while the device is hot` line and thermal status 0 throughout, so no
window had to be dropped. Frame generation was off (`DM_LSFG=0`); instant replay was on and cost 0.5-1.2
ms a frame in this run. The 120 cap's 22 % dropped frames (median 67 of 300) are frames that arrived late
for the 8.3 ms window, not a lower cap. The player watched the game's own speed through the switches
at 120, 90, 60 and 30: nothing runs fast or slow, so a cap changes how often the frame is presented,
not the game's clock.

The whole run before it, 816 s at one cap:

| Run | Cap | Length | Frames | p50 | GPU p50 | Average |
|---|---|---|---|---|---|---|
| 2026-12-16, gameplay | 120 | 816 s | ~70,500 | 8.33-8.40 ms | 5.1-6.3 ms | 87.7 fps, 13.9 W |

Prepare on the phone: 7 min 27 s for 32,118 shaders (1,652 of 236,434 pak members read, the split
targeted by the profile's `shader_map.tsv`, its tables `the profile's, byte for byte` in the split log),
`runtime shaders: 0 missing from the pack`.

Memory: footprint 1,759-1,904 MiB in the 120 run. 353 stutters, mostly in the shader-learning stretch
and the last ~50 windows of the 120 run, after thermal status 1 (SoC peak 105 °C, GPU 5.5 -> 10.9-13.1 ms).

The nx2android runs this profile was derived from:

| Run | Cap | Length | Frames | p50 | GPU p50 |
|---|---|---|---|---|---|
| alpha11 | 30 | 467 s | 14,100 | 33.14 ms | 12.71 ms |
| alpha12 | 60 | 373 s | 20,399 | 16.65 ms | 8-12 ms |
| alpha13 | 60 | 417 s | ~21,200 | 16.6-16.7 ms | 10.2-11.1 ms |

Memory in the alpha13 run: texture peak 701 MB, final 542 MB, GPU pool 227-382 MB, alias region
mapped 3.00 GB (application pool 3.21 GB). 55 alias stale reads remain.

### Android 1.0.5 on AYN Thor

With the Full Game add-on and Turnip 27.0.0-R2, two local players reached the opening shed on
Adreno 740, Android 13. In [the earlier cap comparison](https://github.com/igawa6/peanuts-native/pull/3310#issuecomment-7802168685)
on `979be027`, the 30, 60, 90 and 120 caps gave 29.9, 59.4, 62.8 and 62.9 presented fps at
1× with frame generation off. A full right-stick turn took about one second at each rate reached.
The 60 fps default suits this scene. Game speed at sustained 90 or 120 remains unverified.

## Builds

| Version | Modules |
|---|---|
| 1.0.2 / v131072 | `main=c4067e8cb3258656d8e9b448ee31aa38` `subsdk0=d0f13015e5badf2243d60a2bc9b978dd` `sdk=3644a6760469451cabc99f00c540acc2` |
| 1.0.5 / v327680 | `main=c33bba0dd553dc5ccce667f61d9856c0` `subsdk0=d0f13015e5badf2243d60a2bc9b978dd` `sdk=3644a6760469451cabc99f00c540acc2` |

The updates share 32,079 shaders. The map tags the 39 shaders unique to 1.0.2 and the 23 unique
to 1.0.5 by version. One shared vertex shader first appears in an engine material on 1.0.2 and
a game material on 1.0.5. Grouping inline materials together keeps that shader in the same
package. Its map row names a material present in both updates.

The original 1.0.2 phone split read 1,652 of 236,434 archive members and packed 32,118 shaders
with none missing. On Linux the 1.0.5 split with [the version-aware reader](https://github.com/igawa6/peanuts-native/pull/3512)
read 1,650 of 236,361 members. Its four tables matched the full scan (32,102 shaders).

## What it needs

| Setting | Where | Why |
|---|---|---|
| `shader_groups GlobalShaderCache=global .uexp=game` | `game.tsv` | the engine's global cache plus the material shaders inline in the cooked packages |
| `mem_reserve 0x1030000000`, `mem_alias 0x1008000000`, `mem_stack 0x10000000`, `app_pool 0xCD500000` | `game.tsv` | Unreal's `nninitStartup` reserves a 62 GB region and `FMallocBinned3` takes 37 GB of it; the pool is the 4 GB Switch's 3285 MiB |
| `sys_resource 0x5000000` | `game.tsv` | the NPDM declares 80 MB of system resource |
| NPDM address space type 3 (39-bit) | note only | the NPDM says type 3 (`main.npdm`, META +0xc = 0x37, bits 1-3 = 3); the profile leaves the optional `address_space` row unset because `mem_alias 0x1008000000` and `mem_reserve 0x1030000000` give the same sizes with or without it (`guest_layout.h`) |
| `fps_target 60`, `present_interval display`, `fps_limit 60`, `fps_modes 20,30,40,45,60,90,120`, `fps_limit_max 120` | `game.tsv` | the Switch build is capped at 30; Unreal's own limit is found by name (`t.MaxFPS`), and display pacing with the limiter is how the 90 and 120 caps hold (measured above) |
| `fpslocker c4067e8c… target_f32 0xacf9130/0x0 2 0` | `game.tsv` | the host's own Unreal rows take 15 to 60 only, so 90 and 120 are written into `t.MaxFPS`'s value (the console variable at `0xacf9120`, its value pointer at +0x10, both thread copies) |
| `fpslocker c33bba0d… target_f32 0xbaad130/0x0 2 0` | `game.tsv` | 1.0.5 has a different pointer to the two copies of `t.MaxFPS` |
| `decode oodle` | `pc_build.tsv` | the PC builder needs the Oodle decoder for inline shaders |

## Open

- **Qualcomm system driver.** In [the 1.0.5 Thor tests](https://github.com/igawa6/peanuts-native/pull/1301#issuecomment-7802209831),
  driver `0x802a4035` lost menu colors and crashed in the push descriptor path. Disabling push
  descriptors still left foliage missing. Use Turnip on this device.
- **sRGB present path.** In the nx2android source the sRGB fallback never ran for a normal game
  frame (`im_meta_srgb` stays 0 because the frame goes through `present_one()`), so the picture can
  be lighter than it should be. Whether Peanuts' Android present path needs the same fix is unmeasured.
- **`mem_used`.** Left at 64 MB. If `nnMain` returns at once, the three modules are larger than the
  default and this key has to be set (the Hyrule Warriors: Age of Calamity case in `games/README.md`).

- **The dropped frames at 120** (median 67 of 300) are counted, not explained: whether they are the
  replay worker's 10-20 ms frames or the engine's own 8.3 ms misses is not traced for this title.
