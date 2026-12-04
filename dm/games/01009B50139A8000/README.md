# Doraemon Story of Seasons - Friends of the Great Kingdom

Switch update 1.3.0, SDK 13.3.5, Unity 2020.3.33f1 IL2CPP and NVN graphics. Modules: `main`, `subsdk0` and `sdk`.

## Status

A fresh game got through the farm tutorial. Tilling, sowing, watering, fertilizing, harvesting, gifting, shipping and saving worked. The Turnip run covered 621.09 seconds of active farm and town play after the tutorial, including night and the next day. Peak sampled process PSS was 3514.9 MiB.

| Quick Menu cap | Turnip active play (seconds) | Median (ms) | p99 (ms) | Slowest (ms) |
|---|---:|---:|---:|---:|
| Game owned (30 fps) | 621.09 | 33.359 | 33.373 | 33.382 |
| 30 fps (default) | 25.08 | 33.357 | 33.370 | 33.373 |
| 60 fps | 81.94 | 16.681 | 16.687 | 16.689 |

A matched Castletown walk from the same save landed in the same position at game-owned 30 and display-paced 60. The world clock advanced 14 in-game minutes in 21.02 wall seconds in each mode. Display pacing changes presentation, not the game simulation. The final cap test used the normal Quick Menu, without an environment file.

On Qualcomm the title background rendered black, while the title menu remained visible. Continue loaded the Spring Day 2 diary and Castletown rendered. The stock-driver 60 fps sample covered 26.54 s, 16.680 ms median, 16.686 ms p99, 16.689 ms slowest. Neither driver crashed after the memory fix.

## Tested on

AYN Thor, Snapdragon 8 Gen 2 (Adreno 740), 12 GB, Android 13. Turnip 27.0.0-R2 (git-2648b2059f) and Qualcomm system Vulkan 1.3.128 (69e13475cb), both with fresh pipeline caches.

## Builds

| Update | System build | main build ID |
|---|---|---|
| 1.3.0 | v458752 | `5ba4e2e62ea4254e4e8c815622889d59` |

The full (8.093 s) and targeted (1.833 s) splits found the same 5,573 shaders, with byte-identical map, facts, shader pairs and pipeline pairs.

## Memory

With the survey's 4.375 GiB alias region, New Game crashed in Unity's loading thread at `main+0x8fc0a8`, writing to `0x1fffe0` after the address region reached +4.26 GiB. This matches the null-based write after alias exhaustion described in [Size-aligned regions exhaust the alias address space](../../../docs/reference/memory.md#size-aligned-regions-exhaust-the-alias-address-space). With a 7.375 GiB alias region inside an 8 GiB reservation, the game loads and the alias high-water mark reaches about +6.26 GiB during play. Only virtual space changes. The physical application pool stays at `0xcd500000`.

## Open

The Qualcomm title background is still black. An early Lumis dialogue also briefly appeared over black on Turnip before the farm rendered. Its intended backdrop and later cutscenes were not verified. Later seasons, extended Qualcomm play and companions were not tested.
