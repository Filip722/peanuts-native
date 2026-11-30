# K-Pop Rising - Dream to Shine

<!-- PEANUTS: Android profile and bring-up notes for K-Pop Rising. -->

## Status

On AYN Thor (Snapdragon 8 Gen 2, Adreno 740, 12 GB, Android 13), Turnip 27.0.0-R2 (Mesa 27.0.0-devel `2648b2059f`) ran for 10 minutes 17 seconds past the opening performance. The run exercised conversations, phone messaging, the wardrobe, and the first rhythm rehearsal, including button and left-stick cues. The game wrote multiple autosaves. Game-owned pacing stayed around 30 fps.

| Driver | Frames sampled | Median | Slowest | Peak sampled game-process PSS |
| --- | ---: | ---: | ---: | ---: |
| Turnip 27.0.0-R2, game-owned pacing | 560 | 33.38 ms | 47.15 ms | 2.31 GiB |

Qualcomm's system driver (build `69e13475cb`, driver ID 8, version `0x802a4035`) reached the menu and entered a fresh game, with black patches on the opening stage that were absent on Turnip. Both driver runs started with fresh pipeline caches. The companion catalog had no entry for this title.

## Builds

| Version | Main NSO build ID | Engine and SDK |
| --- | --- | --- |
| 1.0.6962 (`v65536`) | `3c966c75aa7f1891bf92292df79a2d37` | AArch64, Unity 6000.3.19f1 IL2CPP, Nintendo SDK 22.2.5, NVN |

## Shaders

The update's full split found 11,643 shader keys. The targeted split scanned 11 of 102 RomFS files. `shader_map.tsv`, `shader_facts.tsv`, `shader_pairs.tsv`, and `pso_pairs.tsv` matched byte for byte. On the test build machine, the full split took 3.6 seconds and the targeted split took 4.6 seconds. The Vulkan pack contains 13,905 modules, all of which passed `spirv-val --target-env vulkan1.3`.

## Memory

The survey found a 16 MiB system resource and no heap allocation request in the main executable. The provisional profile uses a 5 GiB reservation and a 4.375 GiB alias region. The Turnip run completed without exhausting either region.

## Open

- The opening-stage artifact on Qualcomm's system driver.
- Both drivers log the unimplemented `nvnTextureViewCompare`; the Turnip run continued through the tested scenes.
- Absolute rhythm timing, later songs, co-op, the base build and other devices.
