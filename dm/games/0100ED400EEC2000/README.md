# Story of Seasons: Friends of Mineral Town

Switch update 1.0.5, SDK 8.2.0, Marvelous engine with NintendoWare audio and NVN graphics. The executable loads `main` and `sdk`.

## Status

On Android, 1.0.5 reaches playable farming after a fresh start: character and farm names, the opening tutorials, walking and picking up weeds and stones, the shipping bin, and the next morning's autosave. The game uses its own 60 fps pacing, with the NVN interval at 1. No frame-rate change is applied.

The Android smoke route takes a copy of the Spring Day 3 06:00 autosave. The Turnip replay loaded it, walked out of the farmhouse and picked a weed in the field.

## Tested on

AYN Thor, Snapdragon 8 Gen 2 (Adreno 740), 12 GB, Android 13. Turnip 27.0.0-R2 (Mesa 27.0.0-devel, `git-2648b2059f`, Vulkan 1.4.367). Four active farm windows across Spring 2 and 3 totaled 613.20 seconds of sampled play. Median frame time was 16.671 ms, p99 was 16.678 ms, the slowest was 100.011 ms, and peak sampled PSS was 3481.3 MiB. The clock progressed from daytime through overnight into the next day's play. The shipping guide and the overnight recap were excluded from the timing.

Qualcomm system Vulkan 1.3.128 (driver build `69e13475cb`) loaded the same Spring 3 autosave and passed 27 seconds of player-controlled movement inside the farmhouse. This was a spot check, not a second ten-minute run.

## Builds

| Update | System build | main build ID |
|---|---|---|
| 1.0.5 | v327680 | `64da1f5fc96186983970b193056255ea` |

The package build is v327680. Its full shader scan finds 213 shaders. Its targeted scan produces identical map, facts, shader pairs and pipeline pairs. Full split: 1.242 s. Targeted split: 0.431 s. The memory layout is the survey's starting configuration.

## Open

Later seasons, livestock, and the mines were not tested. No companion was tested.
