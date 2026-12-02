# Minecraft Legends

## Status

616.0 seconds in the campaign tutorial on the final 1,951-shader pack. Median present time 16.667 ms and peak PSS 2.60 GiB. Three timing samples had ring-buffer gaps. Stock Qualcomm Vulkan rendered an incomplete title screen.

## Tested on

AYN Thor, Snapdragon 8 Gen 2 (QCS8550 / Adreno 740), 12 GB, Android 13. Turnip 27.0.0-R2 and short Qualcomm stock-driver checks. No dual-screen companion was exercised. The gameplay evidence comes from the combined test builds.

## Builds

Switch update 1.18.11153.0 (v655360), main build
`70cfe9de82f563656dbee48116c985b5`. The library has 1,940
NVN shaders from RenderDragon material records, in 970 vertex and fragment
pairs, and 11 built-in shaders from the main executable. The game selects
near depth zero for pipeline prebuilds. The full split took 11.40 s and the
106-file targeted split took 1.80 s. All four shader tables matched.

On an AYN Thor with Turnip 27.0.0-R2, the corrected 1,951-shader library
ran for 616.0 seconds of the offline campaign tutorial. The run covered
movement, jumping and wood gathering. The median display interval was
16.667 ms at the game's own cap and peak PSS was 2.60 GiB. Three timing
ring-buffer gaps occurred. The runtime log contained no crash or missing
shader error. The earlier 1,940-shader run had two missing keys that matched
packed records in the main executable.

The stock Qualcomm driver started with the corrected pack but rendered
an incomplete title screen. Update 1.18.19068.0 remains unverified.

## Open

Version 1.18.19068.0, later campaign missions and online modes.
