# Splatoon 3 (`0100C2500FC20000`)

## Status

The 12.0.1 profile targets offline play. With the DLC shader discovery and compressed render-target fixes, Android Prepare accepted the local NUP and the opening tutorial reached player control. Cold background pipeline compilation can omit the tutorial's lighting or ground ink. Disabling background pipelines on Turnip restored the opening on a cold pipeline cache.

The SDK sizes its heap from the reported memory usage. The default 64 MiB leaves a request that does not fit once the 114 MiB of loaded modules are counted. The profile reports 118 MiB, including the profile tool's 4 MiB allowance, so the heap request fits. The Turnip run used 3.09 GiB of the 3.25 GiB heap region. The NPDM declares a 39-bit address space, so the host uses the Switch's 64 GiB virtual alias region.

## Tested on

AYN Thor, Snapdragon 8 Gen 2 / Adreno 740, 12 GB RAM, Android 13. Turnip 27.0.0-R2 (Mesa 27.0.0-devel, `git-2648b2059f`) reached walking, swimming, shooting, the grate section and the final wall-climb prompt on Game owned. Startup graphics pipeline prewarming was off. The process did not crash during that run. On a fresh save the frame-based route reached player control without manual input. I then swam through the ink, jumped down to the crate and fired at the first green balloon. This run used the profile's Background pipelines recommendation and disabled startup preparation manually (`DM_VK_PSO_PREP=0`). It reused the shader parts left by the failed launch.

The full and targeted scans agreed on 31,224 shader keys, including 3,937 first found in Side Order. [DLC shader discovery](https://github.com/igawa6/peanuts-native/pull/3063) has landed on `dev`. Strict Android Prepare matched the generated tables and used a PC-made NUP with Battle-Boosting Bonuses, Inkopolis and Side Order.

## Builds

| Version | Update | `main` | `sdk` |
| --- | --- | --- | --- |
| 12.0.1 | `v2883584` | `90550d9101b015325e1a1c2d4195adb4` | `6a0a2600867712cd6f6c4dec53ae0d9c` |

## Rendering

[Compressed render-target shadows](../../peanuts-docs/reference/rendering.md#block-compressed-textures-as-render-targets-on-the-vulkan-replay) restored character materials and menu labels. On Turnip a cold launch could still skip the draws that light the tutorial and show the ink. The profile recommends Background pipelines off so the first frame that needs a missing pipeline waits for it. This can cause pauses on first use.

The game uses near = -w. Without a seed or a depth hint, the host prepared shader parts for near = 0 and reported the mismatch when the game started. With `depth_mode gl` the first launch selected near = -w.

## Open

- Startup preparation still risks running out of memory. Android killed a cold launch while preparing 27,707 programs. The corrected depth mode did not prevent rapid memory growth. I stopped that replay at 4.9 GiB RSS.
- Android killed NUP creation from raw backups under memory pressure. The successful Prepare run used a PC-made NUP.
- A full active soak, progression to Splatsville and both Expansion Pass destinations in game remain unverified. There is no second-screen companion.
- Qualcomm's stock driver reached character creation, but rendered corrupted character geometry and Android killed that run before player control, even with RAM saver on.
- The base and older updates are unregistered, and online features are out of scope.
