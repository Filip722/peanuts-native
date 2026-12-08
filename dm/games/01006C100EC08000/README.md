# Minecraft Dungeons

## Status

613.7 seconds in Squid Coast at 60 fps, including movement and combat. Median display interval 16.675 ms. Separate short runs measured median/longest intervals of 33.360/33.375 ms at 30 fps and 16.681/16.690 ms at 60 fps. Movement reached comparable positions over the same input duration. Stock Qualcomm Vulkan crashed in vkCmdPushDescriptorSetKHR. A diagnostic fallback rendered some scenery and the player incorrectly.

## Tested on

AYN Thor, Snapdragon 8 Gen 2 (QCS8550 / Adreno 740), 12 GB, Android 13. Turnip 27.0.0-R2 and short Qualcomm stock-driver checks. No dual-screen companion was exercised. The gameplay evidence comes from the combined test builds.

## Builds

Switch update 1.17.0.0 (v1769472), main build
`13f573e3017996e41e3018a128ea6944`. Unreal Engine 4, Nintendo SDK
7.7.0. The shader split reads 14,903 NVN shaders from the two
version 1 shader archives in an early version 8 Unreal pak.

On an AYN Thor with Turnip 27.0.0-R2, the game ran for 613.7 seconds
in Squid Coast with movement, combat and no recorded crash. The median
display interval was 16.675 ms. Separate short runs measured around
30 and 60 fps. The same one-way movement input reached comparable
positions. The frame-rate menu offers 30 and 60 fps through the
Unreal frame cap and sync interval. The default is 60 fps and Game owned remains selectable.

Thor's stock Qualcomm driver crashed in `vkCmdPushDescriptorSetKHR`
on reaching Squid Coast. With the existing descriptor-set fallback
enabled for a diagnostic run, it survived 26 seconds of movement but the
player model and some scenery still had rendering errors. Turnip remains
the verified driver for this profile. Network play and DLC are untested.

The full shader split took 10.67 s. The targeted attempt took 11.02 s and
produced the same tables. Both read the two Unreal shader archives before
scanning RomFS, so Prepare currently falls back to the full file scan.

## Open

Network play, DLC, and a stock-driver fix.

## Android smoke route

From the `camp` seed (a copy of the offline hero), skip the intro and move in Squid Coast toward the village. The replay on Thor with Turnip 27.0.0-R2 reached the shoreline under player control, recorded NVN frame 5,100 and completed the last scripted input. It used the existing prepared pack. A separate fresh full split on the rebased reader reproduced all 14,903 keys and all four shader tables.
