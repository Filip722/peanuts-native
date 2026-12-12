# Minecraft for Nintendo Switch

## Status

612.3 seconds in an offline Creative world. Median game rate 59.9 fps. A stock-driver spot check reloaded and played the same save. The final Turnip build reloaded it and completed Save & Quit.

## Tested on

AYN Thor, Snapdragon 8 Gen 2 (QCS8550 / Adreno 740), 12 GB, Android 13. Turnip 27.0.0-R2 and short Qualcomm stock-driver checks. No dual-screen companion was exercised. The gameplay evidence comes from the combined test builds.

## Builds

Update 1.26.62 (v10747904), main build `84306c1f3543e39becef959079766644`.
RenderDragon uses SPIR-V in RomFS and Vulkan entry points resolved by name.

- The Android rewriter places branch islands within range of the generated
  gates in the large main module.
- The host reads the application's NACP cache quotas for
  `nn::fs::GetCacheStorageMax`. For a `.nup`, the host reads the selected update's
  control record directly.
- The Android Vulkan loader exposes the 1.1 procedures that the game resolves
  by name after requesting a 1.0 instance. The Vulkan profile is keyed to the
  tested main build.

On an AYN Thor with Turnip 27.0.0-R2, an offline Creative world ran for
612.3 seconds of scripted movement, camera and block interaction without a
recorded crash. Median game frame rate was 59.9 fps. Save & Quit persisted the
world. A cold launch with the system driver reloaded it at the saved position
and supported movement and block interaction in a short gameplay test.

Online play and Marketplace remain untested. This profile leaves frame pacing
to the game.

A Turnip replay with the host's package reader from #2458 loaded Creative
and completed Save & Quit. The log showed a cache index maximum of 1, two
created cache stores and a Vulkan 1.1 instance through the SDK lookup.

## Open

Online play and Marketplace.

## Android smoke route

`smoke.tsv` uses a copy of the `creative-reload` seed. It opens My World from the worlds list, then moves and turns underwater. The Vulkan guest log counts the presents, since the current Android smoke harness reads the NVN frame counter.
