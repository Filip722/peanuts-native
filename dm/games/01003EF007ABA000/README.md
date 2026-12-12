# Minecraft: Story Mode – Season Two

## Status

637 measured seconds in Episode One across two windows in the same game process, excluding the host sampler interruption. Median present time 16.670 ms and peak PSS 1.86 GiB. Stock Qualcomm Vulkan resumed the Episode One checkpoint, with softer character textures.

## Tested on

AYN Thor, Snapdragon 8 Gen 2 (QCS8550 / Adreno 740), 12 GB, Android 13. Turnip 27.0.0-R2 and short Qualcomm stock-driver checks. No dual-screen companion was exercised. The gameplay evidence comes from the combined test builds.

The `episode-one-beacontown` smoke replays a copied autosave. On `cb76abd3` with this profile alone, Thor prepared all 102,136 shaders and resumed the Beacontown dialogue. The 86-second Turnip replay reached NVN frame 4,800. The 20-second measurement window ran at 59.97 fps. The same unbound color target 1 clear as on the previous build was logged once, with no missing shaders.

## Builds

Base cartridge version 1.0.0, main build
`4c0a31a26fa2c2eec07ff64c4c68baae`. The Android pack contains 102,136
NVN shaders from the Telltale shader archive.
On Linux, the full split with the TTARCH2 reader from #1647 took 17.78 s. The targeted scan took 2.99 s and matched all four tables and the file list byte for byte.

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
