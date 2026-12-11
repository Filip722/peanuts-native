# Splatoon 3 (`0100C2500FC20000`)

## Status

The 12.0.1 profile targets offline play. With the DLC shader discovery and compressed render-target fixes, Android Prepare accepted the local NUP and the opening tutorial reached player control. Cold background pipeline compilation can omit the tutorial's lighting or ground ink. Disabling background pipelines on Turnip restored the opening on a cold pipeline cache.

The SDK sizes its heap from the reported memory usage. The default 64 MiB leaves a request that does not fit once the 114 MiB of loaded modules are counted. The profile reports 118 MiB, including the profile tool's 4 MiB allowance, so the heap request fits. The NPDM declares a 39-bit address space, so the host uses the Switch's 64 GiB virtual alias region.

## Tested on

AYN Thor, Snapdragon 8 Gen 2 / Adreno 740, 12 GB RAM, Android 13. Turnip 27.0.0-R2 (Mesa 27.0.0-devel, `git-2648b2059f`) reached walking, swimming, shooting, the grate section and the final wall-climb prompt on Game owned. Startup graphics pipeline prewarming was off. The process did not crash during that run. The Android-only smoke route was replayed from a new save on Turnip with `DM_VK_PSO_PREP=0` and `DM_VK_PSO_ASYNC=0`.

The full and targeted scans agreed on 31,224 shader keys, including 3,937 first found in Side Order. Strict Android Prepare matched the generated tables and used a PC-made NUP with Battle-Boosting Bonuses, Inkopolis and Side Order.

## Builds

| Version | Update | `main` | `sdk` |
| --- | --- | --- | --- |
| 12.0.1 | `v2883584` | `90550d9101b015325e1a1c2d4195adb4` | `6a0a2600867712cd6f6c4dec53ae0d9c` |

## Open

- Android Prepare with DLC depends on [the shared DLC shader discovery fix](https://github.com/igawa6/peanuts-native/pull/1570). On-device NUP creation from the raw backups was killed under memory pressure.
- [Compressed render-target shadows](../../../peanuts-docs/reference/rendering.md#block-compressed-textures-as-render-targets-on-the-vulkan-replay) restored character materials and menu labels. Separately, a warm pipeline cache or turning off Background pipelines restores the tutorial lighting and visible ink on Turnip. Correct cold startup with default pipeline settings remains open.
- Android killed the game during cold startup with graphics pipeline prewarming enabled. With both startup prewarming and Background pipelines off, the cold Turnip run passed the smoke route but Android still killed it near the first shooting area. A full active soak, progression to Splatsville, and both Expansion Pass destinations in game remain unverified. There is no second-screen companion.
- Qualcomm's stock driver reached character creation, but rendered corrupted character geometry and Android killed that run before player control, even with RAM saver on.
- `mem_reserve` and the fallback `mem_alias` retain the survey's values. The observed 64 GiB virtual alias size is not process memory. The base and older updates are unregistered, and online features are out of scope.
