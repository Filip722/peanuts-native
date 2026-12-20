# New Super Mario Bros. U Deluxe (`0100EA80032EA000`)
<!-- games table row: sdk=4.4.0 | engine=AArch32, agl -->

## Status

Story Mode reaches Acorn Plains Way on the experimental [ARM32 loader](https://github.com/igawa6/peanuts-native/pull/3332) with the loader and graphics fixes below. The game already reaches 60 fps at its own pace, so the profile leaves the frame rate alone. Importing 1.0.2 needs [the empty BKTR fix](https://github.com/igawa6/peanuts-native/pull/3359) because the update reads the entire RomFS from the base.

## Tested on

AYN Thor, Snapdragon 8 Gen 2, 12 GB, Android 13, Turnip 27.0.0-R2. Android prepared the code and shaders from staged files. The experimental launcher used the full merged RomFS. A fresh Story Mode slot reached the first course with Nabbit, moved, jumped and collected coins. Quick Save restored the same character and lives after relaunch. The smoke inputs need [scripted ARM32 input](https://github.com/darth0n3/peanuts-native/pull/8).

Two fresh saves on the experimental loader at `9457c7a8` with the fixes below reached Acorn Plains Way. The [Vulkan snapshot fix](https://github.com/darth0n3/peanuts-native/pull/9) reduced the longest of the first 12,000 SurfaceFlinger intervals from 1,600 ms to 517 ms on this device. Both runs completed the same 20 inputs.

[The other ARM32 implementation](https://github.com/igawa6/peanuts-native/pull/3271#issuecomment-7805686251) has a [profile for the same build](https://github.com/igawa6/peanuts-native/pull/3383). Its shader tables match apart from a comment. That profile runs on a Retroid Pocket Duo. Both Thor launches stopped before the title in `nvnMemoryPoolMap` after reserving a 1,248 MiB heap.

## Builds

1.0.2 (v131072), SDK 4.4.0, main `aee6dccc06d9c05b42061e2019123a61`. Full and targeted scans found 4,799 shaders and produced identical tables. All 5,208 Vulkan modules passed spirv-val.

## Open

The regular launcher on dev cannot start this profile yet. The experimental build also needs fixes for [absolute symbols](https://github.com/darth0n3/peanuts-native/pull/1), [shader selection](https://github.com/darth0n3/peanuts-native/pull/2), [layer scaling](https://github.com/darth0n3/peanuts-native/pull/3), [empty textures](https://github.com/darth0n3/peanuts-native/pull/4), [stack reuse](https://github.com/darth0n3/peanuts-native/pull/5) and [Mii system data](https://github.com/darth0n3/peanuts-native/pull/7).

The experimental ARM32 host reserves its own guest address space. The profile values for `mem_reserve` and `mem_alias` are unmeasured placeholders.

Course entry can take about 20 seconds. The renderer reports unbound textures at file selection. The two primitive drawer shaders need [the NVN reader](https://github.com/igawa6/peanuts-native/pull/3369). The host's Mii stand-in has no visible head geometry. Multiplayer, Mii modes, later worlds and the system driver are untested.
