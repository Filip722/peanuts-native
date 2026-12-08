<!-- PEANUTS: Android profile for the Switch 1 release of Undertale. -->
# Undertale (`010080B00AD66000`)

## Status

Undertale 1.11 uses the GameMaker runner and Nintendo SDK 4.5.0. The runner calls EGL and compiles GLSL during play. Android presentation depends on [Peanuts Native #995](https://github.com/igawa6/peanuts-native/pull/995). With that presenter alone, both fresh-cache configurations produced a black screen and reported an unresolved `glGetAttribLocation` import. A local test APK with seven additional direct OpenGL forwards rendered the opening and gameplay.

The full shader split scanned all 216 files in the update RomFS and the game executable. It found zero NVN shaders. The generated tables have only their headers. There are no offline NVN shader sources for Fast Prepare to target.

## Tested on

AYN Thor, Snapdragon 8 Gen 2, 12 GB RAM (11.0 GiB reported), Android 13. The test APK combined this profile, presenter PR #995 at `5d63d394252a`, and the OpenGL forwards.

| Launcher Vulkan selection | Gameplay | SurfaceFlinger median / slowest | Peak sampled PSS |
|---|---|---|---|
| Turnip 27.0.0-R2 (`2648b2059f`) | New save, Flowey encounter, Ruins Entrance checkpoint and first bridge and switches. 640.4 s sampled past the opening. | 33.37 / 83.44 ms | 352.1 MiB |
| Stock Qualcomm (`0x802a4035`) | Reloaded the checkpoint and walked into Toriel's first puzzle room. 71.9 s sampled after reload. | 33.37 / 66.73 ms | 337.6 MiB |

Both runs used Qualcomm OpenGL ES 3.2 V@0676.53 (`69e13475cb`) for gameplay and started with empty Vulkan caches. Neither OpenGL run created a Vulkan pipeline key file. The sampled windows exclude startup and title loading; the slowest frame is the maximum in each window. Peak PSS is the game's `dumpsys meminfo` total sampled about every 12 seconds.

The game's saved playtime advanced from 7:20 to 7:30 across 10.006 s measured on the host monotonic clock. The game presented at about 30 FPS under its own pacing.

The `new` Android smoke route starts from an empty save and walks from the flower bed to the first doorway. On `143f070d` with #995 and #1204 applied locally, it presented over 1,500 frames through system Qualcomm EGL on Thor with Turnip 27.0.0-R2 selected for Vulkan. The screenshots and the OpenGL log verify the run separately from the harness’s NVN reach counter. No new stock-Vulkan run was done.

## Builds

| Switch version | Package version | Main NSO build ID |
|---|---|---|
| 1.11 | `v131072` | `24db41fcd513d080b4a3bfe4a0e46cf3` |

The profile loads `main`, `subsdk1` (NintendoSDK_movie), and `sdk`. The host supplies EGL in place of the guest OpenGL driver in `subsdk0`. The NPDM specifies zero system resource. The rest of the memory layout comes from the survey and needs device measurements.

## Open

- Land the Android OpenGL presenter and direct import forwards before retesting on the development line.
- Later areas, alternative endings, and OpenGL rendering on another driver were untested.
- The memory layout is still provisional. The profile leaves frame timing to the game; no alternate cap was tested.
