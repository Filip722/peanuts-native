# Minecraft: Story Mode – Season Two

## Status

637 measured seconds in Episode One across two windows in the same game process, excluding the host sampler interruption. Median present time 16.670 ms and peak PSS 1.86 GiB. Stock Qualcomm Vulkan resumed the Episode One checkpoint, with softer character textures.

## Tested on

AYN Thor, Snapdragon 8 Gen 2 (QCS8550 / Adreno 740), 12 GB, Android 13. Turnip 27.0.0-R2 and short Qualcomm stock-driver checks. No dual-screen companion was exercised. The gameplay evidence comes from the combined test builds.

The `episode-one-beacontown` Android smoke replays a copied autosave and resumes Episode One. With #1397 applied locally, the current-dev build prepared all 102,136 shaders on Thor. Two 85-second replays of the same APK met the frame reach at 60 fps on Turnip 27.0.0-R2. No new stock-driver run was done.

## Builds

Base cartridge version 1.0.0, main build
`4c0a31a26fa2c2eec07ff64c4c68baae`. The Android pack contains 102,136
NVN shaders from the Telltale shader archive. A full split took 17.64 s
on the Linux workstation. A targeted split took 5.08 s and matched all
four profile tables.

On an AYN Thor (QCS8550, 12 GB, Android 13) with Turnip 27.0.0-R2,
Episode One ran through timed dialogue, free movement in Beacontown, block
placement and character interactions. The two measured windows totaled 637
seconds in one game process, excluding the interruption of the host sampler.
Both had a median display interval of 16.670 ms at the game's own cap.
Peak PSS was 1.86 GiB. The runtime log contained no crash or missing shader
error during that playthrough.

A short stock Qualcomm Vulkan run loaded the Episode One autosave and
continued the same scene near 60 fps. Some character textures appeared
softer than on Turnip. Later episodes and online features were outside
these tests.

## Open

Later episodes and online modes.
