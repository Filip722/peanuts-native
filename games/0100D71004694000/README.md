# Minecraft
<!-- games table row: sdk=20.5.14 | engine=RenderDragon | graphics=Guest Vulkan -->

## Status

An offline Creative world ran for 612.3 seconds on Turnip. SurfaceFlinger measured
16.680 ms median and 16.742 ms maximum between presents. Peak PSS was
1,675,676 KiB (1.60 GiB). Save & Quit persisted the world.

## Tested on

AYN Thor, Snapdragon 8 Gen 2 (Adreno 740), 12 GB, Android 13, Turnip 27.0.0-R2.
The longer session used a combined test build. A later replay with the host's
package reader created both stores from the update's cache quotas and
completed Save & Quit after movement and camera input.

## Builds

Update 1.26.62 (v10747904), main build `84306c1f3543e39becef959079766644`.
The guest Vulkan path is locked to this build. RenderDragon uses SPIR-V in RomFS
and looks up Vulkan entry points through the SDK. It requires the rewriter's
branch islands and a 1.1 instance for those lookups.

## Open

Stock Qualcomm only had a short reload and interaction check. A longer run on
the merged runtime, online play and Marketplace were not tested.

## Android smoke route

`smoke.tsv` uses a copy of the `creative-reload` seed. It opens My World from the worlds list, then moves and turns underwater. The Vulkan guest log counts the presents, since the current Android smoke harness reads the NVN frame counter.
