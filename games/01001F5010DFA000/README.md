# Pokémon Legends: Arceus (`01001F5010DFA000`)

Update 1.1.1 (`v262144`) over the base game, SDK 11.4.0. Game Freak's engine between Pokémon Sword's ([0100ABF008968000](../0100ABF008968000/README.md)) and the Trinity engine of Pokémon Scarlet and Legends: Z-A, on NVN, with Havok physics, Wwise sound and Pia / NPLN networking. Modules `main`, `subsdk0` (the movie module, which the profile does not load: `main` takes nothing from it the host does not supply), `subsdk1` (GLSLC) and `sdk`; the `sdk` build (`b39add63…`) is Kirby and the Forgotten Land's ([01004D300C5AE000](../01004D300C5AE000/README.md)). Started from the provisional profile the NSP script wrote from its survey (`games/profile_guess.py`). Plays on the Mac at 30 fps, as on the Switch, from the first boot to free movement on the Obsidian Fieldlands beach (a short check, below). An unsigned IPA is built (4.2 GB); iOS is untested.

## What it needs

| Setting | Where | Why |
|---|---|---|
| 5 GB block: `mem_reserve 0x140000000`, `mem_alias 0x118000000` (4.38 GB), `sys_resource 0x1000000` | [`game.tsv`](game.tsv) | the NPDM declares 16 MB of system resource (virtual address memory); `nninitStartup` sets a 0.02 GB heap and initializes malloc's StandardAllocator over 32 GB of address space (`main+0x2779d8c`), which the host gives 4.06 GB ([StandardAllocators over 12 to 62 GB of address space](../../peanuts-docs/reference/memory.md#standardallocators-over-12-to-62-gb-of-address-space)) |
| Node area cut and 2 MB alignment of large regions (SDK 20's) | `packer/sdk_patches.py` SDK-wide rules, `sdk` build `b39add63…` (Kirby's) | without the alignment the 4.06 GB region goes to the next 1 GB boundary past the node area and does not fit ([1 GB alignment of regions of 1 GB and more](../../peanuts-docs/reference/memory.md#1-gb-alignment-of-regions-of-1-gb-and-more)) |
| `dual_want.tsv` | profile | two post-effect pixel shaders are blended with their output 1 as the second source ([A written secondary blend source](../../peanuts-docs/reference/rendering.md#a-written-secondary-blend-source-nvn-dual-source-blending)) |
| `depth_mode zero` | `game.tsv` | the game sets the near=0 depth mode, so the pipeline bases made before it runs take the `main0_z` vertex entries |
| `pad_layout full` | `game.tsv` | the 3D gamepad layout: the camera is on the right stick |

No `patches.py`, and no host code keyed to this game.

## Bring-up

- **Resolved: a `Break` in `nninitStartup`** (`Break#1 reason=0` at `sdk+0x39fb54`, from `StandardAllocator::Initialize` at `sdk+0x2f98e4` ← `main+0x2779d8c`). The host's cap lowered the allocator's 32 GB to 4.06 GB, but this `sdk` build aligns a region of 1 GB or more to 1 GB, so the region would have started at alias +1 GB and ended past the 4.38 GB alias region. The SDK-wide node-area patch matched this build (implementation 3), the alignment patch had no implementation for SDK 11.4: its placement helper (`sdk+0x34e1d8`) is the SDK 12.3.9 one with 8 more bytes. It is now the alignment patch's second implementation, and both cuts are registered for this build: a build a profile was brought up on takes only registered cuts, so with this profile in `games` the SDK-wide rules no longer reached it (the `Break` came back once). The region lands at alias +0.06 GB.
- **Resolved: an abort on Metal's compiler queue** a few seconds into the language screen (`[AGX] Failed assertion "error == MTLCompilerErrorNoError"` in `findOrCreateComputeFastClearPipeline`, `MTLCompilerService` crash reports in `AGCLLVMStatelessFragmentObject::buildBlendFactor`), with or without the pipeline prebuild. The pipeline was `ha_post_effects.bnsh` variation 4 (`f4f36a03b0c6691d`): an RGBA16Float target blended with destination factor `SRC1_ALPHA`, the shader writing outputs 0 and 1. A temporary log of each blended attachment in `pso_desc` named it as the last pipeline before the abort. `DM_NVN_DUAL_WANT` then listed a second one, `ff45da02e225f961`, in the first minute.
- `[RED] no render target could get an MTLTexture` once at boot ([Passes with no render target](../../peanuts-docs/reference/rendering.md#passes-with-no-render-target)); no other red line on the route below.
- The NSP script's rewrite step was reused after the alignment rule was added: it keyed only the patch files that name one of the modules' builds ([The packing script in detail](../../peanuts-docs/development/development.md#the-packing-script-in-detail)).

## Performance and memory

- On the Mac (M6): 30 fps as on the Switch (`power` lines: 30.0 fps, CPU 0.64 W, about 20% of a core), with long frames of 100–260 ms where new pipelines are first built (that run's archive was made for the near=−w depth mode, before `depth_mode zero`; the Mac build from this profile makes the near=0 bases, not measured on the route since). Resident memory 2.7 GB and 1.46 GB of Metal allocations on the beach after 7.5 minutes.

## Files and shaders

- RomFS 6.0 GB, 19,101 files: effects (`bin/effect`, 2.5 GB), 678 GFPAK archives under `bin/archive` (1.6 GB, every entry Oodle Kraken: [Oodle entries of GFPAK archives](../../peanuts-docs/reference/shaders.md#oodle-entries-of-gfpak-archives)), Wwise banks (`bin/sound/NX64/wwise/bank/Default.pck` is the `romfs_marker`), message tables, compiled scripts (`bin/haxe`, `.blua`), and Trinity-style model files (`.trmdl`, `.trmsh`, `.trmtr`). The game probes `arc/data.trpfd` and `arc/data.trfmd` (Trinity's pack index), which it does not ship.
- Shaders: 12,851, by where each first appears: 11,352 in the effects' particle files (`.ptcl`), 1,386 in the loose BNSH files of `system_resource/gfx2/shader` (materials, terrain, water, grass, lighting, shadows, post effects), 73 in the GFPAKs, 40 in `main`. 6,156 pixel shaders, 5,474 of them write exactly colours 0 and 1.

<!-- PEANUTS begin: picture shapes -->
## Picture shapes (Android)

**Untested.** Game settings › Display offers **Fill the screen** on 1.1.1 through 12 `aspect_plan` rows that nobody has seen on a device (the game is not in `release/aspect-tested.tsv`, and the Fill choice says so). They are every place this build's main has the float 16/9 built in code, from a scan of the code on 2026-11-21 with each expected word read on the pack; no community patch stands behind them. With Fill the 3D view may follow the screen, the HUD and menus may not, or the game may draw wrongly or not start. Fit and Stretch are unchanged. Open: every screen, at any shape.

<!-- PEANUTS end -->

## Mac routes

- The work folder's `run/boot.sh <log> [secs] VAR=value…` runs `build/plahost` (a renamed copy of the host) on the NSP script's build, RomFS image and shader libraries; `run/ctl.sh` and `run/step.sh <shot> [wait] <presses…>` are Sword's (presses through `DM_CTL`, screenshots of the next frame). Run headless.
- From a fresh save (`DM_KBD=<name>` answers the name): A at the language screen (about 70 s after start with the archive opening and the first shaders), A presses through Arceus's questions and the name, the fall through the rift, waking on the beach, Professor Laventon and the three Pokémon, then the player walks (`LUp`, `LRight`).
- The route checked on the Mac: language, name, the opening, the beach with Laventon, Cyndaquil, Rowlet and Oshawott, and a walk through the grass toward the first marker. The game had not saved yet, so there is no reference save.

## Found on this game

General changes first needed here; each applies to every game:

- **The node area and 32 MB region alignment cuts of `sdk` `b39add63…`, and the SDK 11.4.0 implementation of the SDK-wide alignment patch** (`sdk_patches.py` `MATCH_CUTS`; the build's row was removed on 2026-10-29, as the rules give the same cuts): [1 GB alignment of regions of 1 GB and more](../../peanuts-docs/reference/memory.md#1-gb-alignment-of-regions-of-1-gb-and-more).
- **Dual-source blending for NVN shaders** (`dmsh_build.py` `fs_dual`, `main0_d`, the profile's `dual_want.tsv`, `DM_NVN_DUAL_WANT`; `pso_desc` `pso_reads_src1`): [A written secondary blend source (NVN dual-source blending)](../../peanuts-docs/reference/rendering.md#a-written-secondary-blend-source-nvn-dual-source-blending).
- **The NSP script's rewrite key always covers `sdk_patches.py`** (`patch_files`): [The packing script in detail](../../peanuts-docs/development/development.md#the-packing-script-in-detail).

- [Reviewed community FPS timing plans on Android](../../peanuts-docs/reference/frame-rate.md#reviewed-community-fps-timing-plans-on-android): exact-build clock and activity corrections, including Game owned and supported target bounds.

## Android (Peanuts Native)

PEANUTS: built on the device and played on an AYN Thor (Adreno 740, Turnip) through the opening to the first field, initially at the original 30 fps. The current optional Android timing correction is described below. Two things were missing during bring-up:

- The device's shader split could not decode the 678 GFPAK archives (Oodle Kraken): it now runs the game's own decoder in the app's host library, as it does for an Unreal game's shader archives (`shader_split.py` `oodle`, `ue_ondevice.py`).
- People and Pokémon were not drawn: the game skins them with transform feedback (vertex shader `3374449f919e50db` captures three outputs into buffers of stride 12 / 4 / 4), which the Vulkan replay skipped. It captures now (`engine/gfx/vk_android/vka_tf.c`, `VK_EXT_transform_feedback`; `DM_VK_XFB=0` turns it off).

<!-- PEANUTS --> The [targeted shader split](../../peanuts-docs/development/android/SHADERS.md#targeted-split) for 1.1.1 uses [the observed file list](shader_files.tsv). With the Linux Oodle decoder, it read 1,874 of 19,095 RomFS files and reproduced all 12,851 shader records by package SHA-256.

## Android community FPS timing corrections

Android defaults to 60 with a reviewed port of Fl4sh9174's 1.1.1 Dynamic FPS clock. It measures elapsed time through the game's system-tick import, bounds a simulation step to 1/15 second, and replaces two former 1/30-second constants. The game's nanosecond frame period follows the selected target. The source mod's fixed 60 FPS minimum period is replaced by the live cap; 90/120 remain experimental.

The helper uses separate RX code and RW data pages. The original function used as the source mod's code cave stays intact. The inserted call preserves caller registers, full SIMD registers, NZCV and FPSR, including X8 which is live at the hook. Game owned omits the code/memory writes and retains the original 30 FPS path. Choices are 20/30/40/45/60/90/120 plus Game owned.

The actual ARM64 clock fixture passed 1,088 checks: equal elapsed time and nanosecond periods at every requested target, first-frame initialization, live X8 preservation and long-pause bounds. A bounded Turnip run reached the playable beach at about 59–60 FPS; live memory reads showed roughly 16.9 ms simulation steps. An earlier run stopped at a fresh-save naming prompt because the harness did not supply a name. Broad gameplay, later areas and high-rate physics remain unvalidated.

Source: [Fl4sh9174 Switch emulator mods](https://github.com/Fl4sh9174/Switch-Emulator-Ultrawide-FPS-Mods), reviewed commit `5eed21701e8091389e2e746f073f694ea2ad4ec6`. These community timing patches are separate from FPSLocker Warehouse configs.

## Poké Ball flight

The flight update in 1.1.1 consumes a clock value in 30 Hz ticks. Counting a full tick per update applies drag and lift twice as often at 60 fps, which shortens a throw. [PLA Recomp’s flight analysis](https://github.com/MrWifi1143/LZA-Recomp/blob/ad3540dc69c937b0c1afdaa323a4f95213c34dbe/runtime/hle/fps60.c#L619-L647) identified the clock call. The Android plan scales its result at `main+0x1a71a40` by `30 × elapsed seconds` from the existing dynamic clock (`d+0x14`). This keeps a paused clock at zero and retains fractional ticks. Only the flight caller changes. The same path handles other thrown items. Game owned skips the plan.

On AYN Thor (Adreno 740, Android 13, Turnip 27.0.0-R2) I aimed regular Poké Balls toward the ledge in the beach tutorial, held ZR for 1.45 seconds and left both sticks alone within each sequence. Frame generation was off. At 60 → 30 → 60 fps, the landing sparkle moved from y=386 to 353 to 387 in the original 960×540 recordings. With the change it landed at y=362, 358 and 360. Compare within each sequence because the camera was lined up again between runs. These are screen coordinates. I also caught Cyndaquil at 60 fps.

The 300-frame samples ending at frames 32700 and 34500 measured 16.67 ms median (19.95 ms maximum) at 60 fps and 33.31 ms (33.77 ms maximum) at 30. Jet Balls ([#277](https://github.com/igawa6/peanuts-native/issues/277)), other thrown items and 90/120 fps remain unverified.

## Battles and cinematics

In 1.1.1 the cinematic player adds two 60 Hz frames per update. A 60 fps cap doubles playback speed. The Android clock now publishes a whole-frame count at `d+0x38` for the three cinematic sites, carrying the fraction at `d+0x34`. This lets a 60 fps update move the camera by one frame, and a 30 fps update by two.

Active battle sequences and timed script commands consume 30 Hz ticks. The same clock accumulates fractional ticks at `d+0x28` and publishes whether to advance at `d+0x2c`. Each runs at most once per update so commands are never skipped to catch up. Inactive sequences still report completion. The script engine keeps polling for inputs and battle results every update. Scripted movement uses the fractional step at `d+0x30` and leaves instant camera cuts alone. Game owned skips the plan.

[PLA Recomp’s cinematic counter locations](https://github.com/MrWifi1143/LZA-Recomp/blob/ad3540dc69c937b0c1afdaa323a4f95213c34dbe/tools/patches.py#L111-L140) and [battle and movement timing notes](https://github.com/MrWifi1143/LZA-Recomp/blob/ad3540dc69c937b0c1afdaa323a4f95213c34dbe/runtime/hle/fps60.c#L569-L616) helped identify these sites. The profile uses the elapsed time measured by the existing Android clock.

On an AYN Thor (Adreno 740, Android 13, Turnip 27.0.0-R2), I matched six automatic camera cuts during the opening phone transformation in 960×540 recordings sampled at 20 Hz. They spanned 17.0 s at 30 fps, 8.5 s at 60 fps before the change, and 17.0 s at 60 fps with the new clock. The five individual intervals matched the 30 fps run (3.5, 4, 3, 3 and 3.5 seconds). The log held 60.0 fps through the scene. The 300 frames ending at frame 4500 had a 16.67 ms median and 16.79 ms maximum.

I replayed the first Volo battle from the same save with Cyndaquil. From the cut to the player to the wide battle view, I measured 4.95 s at 30 fps, 2.50 s at the previous 60 fps and 4.80 s at patched 60 fps. From the victory cut to Volo until fade-out, I measured 3.85, 2.00 and 3.80 s respectively. The patched run completed the battle and returned to the village. The five-second samples during combat ranged from 58.6 to 60.2 fps.

I replayed [Kleavor’s entrance](https://github.com/igawa6/peanuts-native/issues/3093#issuecomment-7762998706) from the same save at Grandtree Arena on Thor with Turnip and frame generation off. I sampled 960×540 recordings at 20 Hz, from the first visible frame of the tree shot after the roar to black after the title. The original 105-word plan took about 24.3 s at 30 fps and 13.8 s with a 60 fps cap. At the higher cap the camera showed empty rocks and the title appeared over Kleavor’s legs. With the 301-word plan at 60 fps it took about 24.1 s. The camera followed the leap and framed Kleavor at the title. The game reached the battle tutorial. The original run dipped below 60 fps, so these are elapsed times.

## Dialogue, camera and held directions

The message printer counts updates between groups of characters. At +0x2b31854 the 30 Hz tick now advances that counter. The game's own text speed still decides when to print. The camera's three calls to the turn-rate getter at +0x193c2c4 scale its return value by the fractional step at `d+0x30`. See [PLA Recomp’s camera and printer notes](https://github.com/MrWifi1143/LZA-Recomp/blob/ad3540dc69c937b0c1afdaa323a4f95213c34dbe/tools/patches.py#L76-L91) for the underlying timing issues.

The pad handler reloads its countdown when the button mask changes and when a repeat is due. Only its decrement at +0xc9ac44 uses the 30 Hz tick. The game still checks new presses and releases every update.

On the same Thor and driver, a 220 ms Down press in Settings moved one row at 30 fps, three at 60 fps before this change and one at 60 fps after. A longer hold repeated after about 300 ms and every 100 ms thereafter. A full right-stick turn at the beach took about 3.17, 1.58 and 3.15 seconds respectively. The Settings help line at Slow took about 1.33, 0.67 and 1.37 seconds. Text reveal and the pauses between messages are separate.

From the Satchel at Grandtree Arena, one 220 ms ZR press reached Save at 30 fps but skipped to Help with the original 60 fps plan. With the updated 60 fps plan it reached Save, a 220 ms ZL press moved back one tab and a 450 ms hold still repeated. I also saved successfully.

On the Thor system driver (Adreno 740, Vulkan 1.3.128) I checked only the updated 60 fps cap. The same 220 ms ZR press reached Save and saving succeeded. The field ran at 35–38 fps and the log warned about a texture copy (VkFormat 129). I measured the entrance on Turnip only.

## Event pauses, sky motion and food timers

The text printer controls character reveal. Separate [Lua waits](https://github.com/MrWifi1143/LZA-Recomp/blob/ad3540dc69c937b0c1afdaa323a4f95213c34dbe/runtime/hle/fps60.c#L489-L564) control pauses between lines. At +0x15ba460, a yielded thread can skip a resume between 30 Hz ticks only when the previous Lua frame points to the backward jump of a counter loop. The check bounds the saved PC within the prototype, checks the preceding call, then matches the 14-instruction loop with a comparison and increment using the same counter. On a skipped resume it returns the same completion flag as the original function. All other polls still run each update.

In 1.1.1 I found 14,643 matches across 872 of 874 scripts. Every match incremented the counter by one and included the skip check and yield. On Thor with Turnip 27.0.0-R2, the first three opening dialogue gaps at 30 fps were about 2.20, 1.20 and 2.17 seconds. At 60 fps they changed from 1.13, 0.62 and 1.13 seconds to 2.07, 1.12 and 2.23 seconds.

Four [environment updates](https://github.com/MrWifi1143/LZA-Recomp/blob/ad3540dc69c937b0c1afdaa323a4f95213c34dbe/tools/patches.py#L94-L111) use the fractional 30 Hz step. Two scale phase increments directly and two adjust the common divisor for a group of phases. At full upward camera pitch on Prelude Beach, the cloud pattern moved about 8 pixels over six seconds at 30 fps and 14 at 60 fps before this change. Afterward it moved about 6 and 7 pixels respectively at 960×540. Wind was checked only at the arithmetic level.

Both [timed item updates](https://github.com/MrWifi1143/LZA-Recomp/blob/ad3540dc69c937b0c1afdaa323a4f95213c34dbe/runtime/hle/fps60.c#L645-L703) decrement on the whole 30 Hz tick. The eating timer uses elapsed seconds only for its normal 1/30 second step. In an ARM64 fixture both 300-tick countdowns and a ten-second eating timer lasted five seconds at 60 fps before and ten afterward. Paused and scaled inputs stayed unchanged. Feeding in the field and mounted jumps remain unverified.
