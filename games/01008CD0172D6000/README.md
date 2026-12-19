# DREDGE (`01008CD0172D6000`)
<!-- games table row: sdk=14.3.0 | engine=Unity 2021.3.5f1 IL2CPP, FMOD -->

## Status

The Android pack needs the IL2CPP method-pair tail call fix in [#2495](https://github.com/igawa6/peanuts-native/pull/2495).
Without it the rewriter treats the call at main+0x1c4a08 as a jump table and stops.
Prepare recognized all four add-ons. The game reported IDs 1 to 4 and showed Complete Edition.

## Tested on

AYN Thor, Adreno 740, Android 13, Turnip 27.0.0-R2. From a new save, fished, sold the catch, crossed from Greater Marrow
to Little Marrow, rested until dawn, fished after dark and repaired the boat. Delivered the package, researched the hydraulic rod and reloaded day five at Greater Marrow.

Game owned uses interval 2 (30 fps). At 60 fps, presentation follows the display. Holding forward for eight seconds from
the first dock reached the same channel and advanced the clock from 06:00 to 06:40 at both rates.
The last 15 seconds afloat in the Game owned check gave 33.33 ms median, 33.34 ms p99 and 33.34 ms slowest.

The 60 fps run started with an empty pipeline cache and lasted 30 min 40 s from boat control. SurfaceFlinger recorded
59.97 fps, 16.66 ms median, 16.67 ms p99 and 66.66 ms slowest, excluding two sampler gaps of 5.46 and 10.68 seconds.
The game stayed in one process. Peak sampled PSS was 2,849 MiB.

## Builds

1.5.3 (v786432), main `f716d367a6d7f5ba674ac0fa4f7194f5`, SDK 14.3.0. Unity 2021.3.5f1 IL2CPP, NVN and FMOD.
The card includes 1.0.1. Only 1.5.3 is registered.

## Open

The system driver, later chapters and the individual expansion quests are untested.

## Shaders

The full and targeted splits found 7,853 shaders and produced identical tables. All 8,762 Vulkan modules passed spirv-val.

## Memory

The NPDM selects the 39-bit address space and declares 16 MiB of system resource. The alias mappings reached at least
6.25 GiB into the 64 GiB region. The reserve and fallback alias sizes are estimates.
