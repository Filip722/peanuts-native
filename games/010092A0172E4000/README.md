# It Takes Two (`010092A0172E4000`)

Update 1.0.2 (v131072) over the base game; Unreal Engine 4 with Nintendo's NVN RHI. Modules
`main`, `subsdk0` (NintendoSDK movie library) and `sdk`. The RomFS is one 10 GB Unreal pak,
`Nuts/Content/Paks/Nuts-Switch.pak`, whose index holds no shader code archive: the shaders are
inline in the cooked packages (Oodle) beside `Engine/GlobalShaderCache-GLSL_SWITCH.bin`.

## Status

Playable on Android with Turnip. It boots from the library into the game with sound and player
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

## Builds

| Version | Modules |
|---|---|
| 1.0.2 / v131072 | `main=c4067e8cb3258656d8e9b448ee31aa38` `subsdk0=d0f13015e5badf2243d60a2bc9b978dd` `sdk=3644a6760469451cabc99f00c540acc2` |

## What it needs

| Setting | Where | Why |
|---|---|---|
| `shader_groups GlobalShaderCache=global #Engine/=engine #Nuts/=game` | `game.tsv` | the engine's global cache plus the material shaders inline in the cooked packages |
| `mem_reserve 0x1030000000`, `mem_alias 0x1008000000`, `mem_stack 0x10000000`, `app_pool 0xCD500000` | `game.tsv` | Unreal's `nninitStartup` reserves a 62 GB region and `FMallocBinned3` takes 37 GB of it; the pool is the 4 GB Switch's 3285 MiB |
| `sys_resource 0x5000000` | `game.tsv` | the NPDM declares 80 MB of system resource |
| NPDM address space type 3 (39-bit) | note only | the NPDM says type 3 (`main.npdm`, META +0xc = 0x37, bits 1-3 = 3); the profile leaves the optional `address_space` row unset because `mem_alias 0x1008000000` and `mem_reserve 0x1030000000` give the same sizes with or without it (`guest_layout.h`) |
| `fps_target 60`, `present_interval display`, `fps_limit 60`, `fps_modes 30,60,90,120`, `fps_limit_max 120` | `game.tsv` | the Switch build is capped at 30; Unreal's own limit is found by name (`t.MaxFPS`), and display pacing with the limiter is how the 90 and 120 caps hold (measured above) |
| `fpslocker c4067e8c… target_f32 0xacf9130/0x0 2 0` | `game.tsv` | the host's own Unreal rows take 15 to 60 only, so 90 and 120 are written into `t.MaxFPS`'s value (the console variable at `0xacf9120`, its value pointer at +0x10, both thread copies) |

## Open

- **The shader split is checked.** A full split of the retail image (`shader_split.py` with
  `DM_OODLE_OOZ` on the open decoder, 2026-12-16) read the pak through `uepak.py`'s inline
  cooked-package path and found 32,118 shaders (geometry 81, pixel 24,779, vertex 5,087, compute
  2,171; sources: game 29,531, global 1,565, engine 1,022; 5,087 variation pairs) and its four tables
  are byte for byte the ones here, so the tables are this repository's own output and not the
  port's. It wrote `shader_files.tsv` (one row, `Nuts/Content/Paks/Nuts-Switch.pak`). On the phone the
  same split reads 1,652 of the pak's 236,434 members (the ones `shader_map.tsv` names) and writes
  `its tables are the profile's, byte for byte` (split log, 2026-12-11), then packs 32,118 shaders in
  7 min 27 s with `runtime shaders: 0 missing`.
- **sRGB present path.** In the nx2android source the sRGB fallback never ran for a normal game
  frame (`im_meta_srgb` stays 0 because the frame goes through `present_one()`), so the picture can
  be lighter than it should be. Whether Peanuts' Android present path needs the same fix is unmeasured.
- **`mem_used`.** Left at 64 MB. If `nnMain` returns at once, the three modules are larger than the
  default and this key has to be set (the Hyrule Warriors: Age of Calamity case in `games/README.md`).

- **The dropped frames at 120** (median 67 of 300) are counted, not explained: whether they are the
  replay worker's 10-20 ms frames or the engine's own 8.3 ms misses is not traced for this title.
