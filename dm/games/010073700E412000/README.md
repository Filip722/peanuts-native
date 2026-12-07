# Doraemon Story of Seasons

Switch update 1.1.0, SDK 5.5.0, Unity 2017.4.10f1 IL2CPP and NVN graphics. Modules: `main`, `subsdk0` and `sdk`.

## Status

A fresh game got through the town tour and farm tutorial. Tilling, sowing, watering, fertilizing, harvesting, gifting, shipping and saving worked. After the tutorial, seven verified windows covered 627.60 seconds of farm movement and chores on Turnip, in daylight and after dark. Game owned runs at 60 fps without a timing patch. The SurfaceFlinger median was 16.677 ms, p99 was 16.684 ms and the slowest interval was 33.361 ms. Peak sampled process PSS was 2747.9 MiB. The farm clock advanced about one in-game minute per wall second.

On Qualcomm, Continue loaded the Spring Day 4 autosave made on Turnip. Another 29.15 seconds of walking and field work held a 16.674 ms median, with a slowest interval of 16.682 ms. Neither run crashed.

The Android smoke route takes a copy of the Spring Day 4 06:00 autosave. On Turnip R2 the replay loaded that diary, left Noby’s house and walked to the fields.

## Tested on

AYN Thor, Snapdragon 8 Gen 2 (Adreno 740), 12 GB, Android 13. Turnip 27.0.0-R2 (git-2648b2059f) and Qualcomm system Vulkan 1.3.128 (69e13475cb). Both drivers started with fresh pipeline caches.

## Builds

| Update | System build | main build ID |
|---|---|---|
| 1.1.0 | v196608 | `d5285c0a02fdc14ca1c961fec60a3b47` |

The full (2.295 s) and targeted (2.269 s) splits found the same 586 shaders, with byte-identical map, facts, shader pairs and pipeline pairs.

## Memory

The initial profile reported 64 MiB occupied, but the game had 68 MiB of loaded modules. Its first heap request, `0xc9400000`, could not fit alongside the modules. It then hit its abort path at `main+0xf552b4`, shown as a CPU instruction failure. Reporting 72 MiB in use keeps the physical app pool unchanged and matches the `0xc8c00000` heap accepted in the device probe. Android starts the game with the 72 MiB charge baked into the profile, without the probe override.

## Open

Later seasons, extended play on Qualcomm and companion support were not tested.
