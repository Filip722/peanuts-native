<!-- PEANUTS: Android profile for the Switch 1 release of Undertale. -->
# Undertale (`010080B00AD66000`)

## Status

Undertale 1.11 uses the GameMaker runner and Nintendo SDK 4.5.0. The runner calls EGL and compiles GLSL during play. Android presentation depends on [Peanuts Native #995](https://github.com/igawa6/peanuts-native/pull/995).

The full shader split scanned all 216 files in the update RomFS and the game executable. It found zero NVN shaders. The generated tables have only their headers. There are no offline NVN shader sources for Fast Prepare to target.

## Tested on

The updated game was surveyed and split on Linux. The Android build and run on a handheld are tracked below.

## Builds

| Switch version | Package version | Main NSO build ID |
|---|---|---|
| 1.11 | `v131072` | `24db41fcd513d080b4a3bfe4a0e46cf3` |

The profile loads `main`, `subsdk1` (NintendoSDK_movie), and `sdk`. The host supplies EGL in place of the guest OpenGL driver in `subsdk0`. The NPDM specifies zero system resource. The rest of the memory layout comes from the survey and needs device measurements.

## Open

- Check startup, gameplay, saving and reloading on AYN Thor with Turnip 27.0.0-R2 and the stock Qualcomm driver after #995 lands.
- Measure frame times, game speed and peak memory during play before offering a frame-rate cap.
- Check first launches with fresh caches and attach the driver logs. Confirm whether this OpenGL path produces a Vulkan pipeline key file.
