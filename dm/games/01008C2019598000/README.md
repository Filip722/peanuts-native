# Bluey: The Videogame

<!-- PEANUTS: Android profile and bring-up notes for Bluey. -->

## Status

Single-player testing on AYN Thor reached the Heeler house hallway and bedroom on Turnip, including the first toy pickup and resuming the next objective after an app restart. On the stock driver, play continued downstairs through the second toy pickup and autosave. The profile uses the game's own frame pacing.

## Builds

| Version | Main NSO build ID | Engine and SDK |
|---|---|---|
| 1.0.13 (`v851968`) | `421b149333cb768405aaee0da422d12100000000000000000000000000000000` | AArch64, Unity 2022.3.62f2 IL2CPP, FMOD, Nintendo SDK 19.3.14, NVN |

The package version comes from the update's control data. The game's title screen displays `v1.0.10(65)C`.

## Shaders

The Unity and GLSLC readers found 4,470 shader keys in the update (2,193 vertex, 2,197 pixel, 79 compute and one geometry). The packed Vulkan library contains 5,453 modules, all of which passed `spirv-val --target-env vulkan1.3` when read back. The Turnip opening run reported no missing shader keys.

## Memory

The provisional 4.375 GiB alias region failed before character selection. Unity's startup allocator reserves 3.14 GiB. During the first-run update notices, Unity's `ALLOC_DEFAULT_THREAD` received a null pointer for a 16 MiB allocation and tried to write to `0xffffe0` at `main+0x6d8c1c`. The run had mapped about 1 GiB of the 3.21 GiB physical application pool. [Viewfinder](../0100F9D023176000/README.md#memory-and-frame-rate) uses a 16 GiB alias region for the same allocator failure. Bluey maps past +5.8 GiB during the opening with that layout. The profile retains the original stack, heap and physical pool sizes.

## Tested on

AYN Thor with Snapdragon 8 Gen 2, Adreno 740 and Android 13.

- **Turnip 27.0.0-R2** (Mesa 27.0.0-devel `2648b2059f`, Vulkan 1.4.367, driver ID 18, version `0x6863063`). The game rendered the opening, hallway and bedroom. A 22-second gameplay check confirmed movement and camera tracking. Picking up the toy with Y committed a save. On restart, Continue restored the bedroom with the next objective active. The host opened stereo audio output, and a 22.8-second gameplay capture contained non-silent output.
- **Stock Qualcomm 512.676.53** (driver ID 8, version `0x802a4035`, build `69e13475cb`, Vulkan conformance 1.3.1.0). A 23-second gameplay smoke test from the same checkpoint confirmed movement and rendering. The run continued downstairs, picked up the next toy with Y and committed a save. A 25.8-second capture contained non-silent stereo audio. The launcher briefly showed its graphics preparation indicator. No driver-specific rendering defect, crash or missing shader was observed in the test route.

## Open

- Longer play sessions and later episodes. Frame times, game speed and peak memory still need a longer run.
- Local co-op, the standalone base build, other Android devices, macOS and iOS.
