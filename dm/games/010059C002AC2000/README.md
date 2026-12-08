# Minecraft: Story Mode – The Complete Adventure

## Status

615.9 seconds in Episode One, including dialogue, movement, inventory, and training. Median present time 16.669 ms and peak PSS 1.08 GiB. Stock Qualcomm Vulkan resumed the Episode One checkpoint, with softer character textures.

## Tested on

AYN Thor, Snapdragon 8 Gen 2 (QCS8550 / Adreno 740), 12 GB, Android 13. Turnip 27.0.0-R2 and short Qualcomm stock-driver checks. No dual-screen companion was exercised. The gameplay evidence comes from the combined test builds.

## Builds

Base cartridge version 1.0.0, main build
`c030115577de4703e8bdcf85eccf440f`. The Android pack contains 2,695
NVN shaders from the Telltale shader archive.

SDK 0.12.17 aliases thread stacks in a fixed low-address region. On
Android, its allocator uses the host's reserved stack region after
`nnosInitialize`. The profile reports NVN 52.32, which satisfies the
game's renderer initialization check.

On an AYN Thor with Turnip 27.0.0-R2, Episode One ran for 615.9 seconds
without a crash or a missing shader error. The run covered timed dialogue,
free movement, inventory, two chest interactions and the outdoor training
sequence. SurfaceFlinger measured a median present interval of 16.669 ms
(about 60 fps) without a frame-rate override. Peak PSS was 1.08 GiB.

A short stock Qualcomm Vulkan run loaded the same Episode One checkpoint
and continued rendering near 60 fps. Some character textures appeared
softer than on Turnip. Later episodes and online features were outside
these tests.

The full shader split took 9.57 s on the Linux workstation. The targeted
split took 0.55 s and matched all four profile tables.

## Open

Later episodes and online modes.

## Android smoke route

The `episode-one-treehouse` seed is a copy of the Episode One autosave. The route advances from the title into the treehouse conversation. Thor with Turnip 27.0.0-R2 reached the dialogue and logged NVN frame 6,900. The log shows that the legacy allocator relocation ran before the worker threads started.
