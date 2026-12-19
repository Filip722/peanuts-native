# Minecraft Dungeons
<!-- games table row: sdk=7.7.0 | engine=Unreal Engine 4 -->

## Status

On Turnip, 613.7 seconds of movement and combat in Squid Coast at the 60 fps cap completed without a recorded crash. The median display interval was 16.675 ms. Separate short runs measured median and longest display intervals of 33.360 and 33.375 ms at 30 fps, and 16.681 and 16.690 ms at 60 fps. The same movement input reached comparable positions at both caps. The profile defaults to 60 fps and also offers Game owned.

## Tested on

AYN Thor, Snapdragon 8 Gen 2 (QCS8550 / Adreno 740), 12 GB, Android 13. Turnip 27.0.0-R2 gameplay and short Qualcomm system driver diagnostics, using the bring-up build. In a separate same-APK smoke comparison (`af16d86deec8`), both runs loaded a copied `camp` save, skipped the intro and reached player control in Squid Coast from a freshly prepared pack.

## Builds

Switch update 1.17.0.0 (v1769472), main build `13f573e3017996e41e3018a128ea6944`. The game uses Unreal Engine 4, Nintendo SDK 7.7.0 and NVN. Full and targeted splits found 14,903 NVN shaders and produced byte-identical profile tables. The targeted pass ran the Unreal archive decoder and skipped the raw RomFS scan.

## Open

The Qualcomm system driver (build `69e13475cb`, version `0x802a4035`) crashed in `vkCmdPushDescriptorSetKHR` on reaching Squid Coast. With `DM_VK_PUSH_DESC=0`, the game survived 26 seconds of movement but drew the player and some scenery incorrectly. Use Turnip for this profile.

Movie-related freezes and muffled narrator audio were reported separately in [#1762](https://github.com/igawa6/peanuts-native/pull/1762) and [#2144](https://github.com/igawa6/peanuts-native/pull/2144). Network play and DLC are outside the profile author's coverage.
