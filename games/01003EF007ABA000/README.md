# Minecraft: Story Mode - Season Two
<!-- games table row: sdk=4.5.0 | engine=Telltale Tool -->

## Status

Episode One runs at the game's own 60 fps. From a new story, Jesse can make timed choices, walk through Beacontown, build Nell's statue and interact with Wink and Reuben's memorial.

## Tested on

AYN Thor, Snapdragon 8 Gen 2 (Adreno 740), 12 GB, Android 13, Turnip 27.0.0-R2. On `fa30066176e1`, a 33-minute run from an empty pipeline cache included 18m35s of sampled play in Beacontown. Those windows averaged 59.97 fps with a median display interval of 16.675 ms and a longest interval of 33.351 ms. Peak game PSS was 1,957 MiB. No audio underruns were logged.

The Android smoke starts a new story, selects Jesse, answers the opening dialogue and walks into the plaza.

## Builds

Switch 1 base game 1.0.0, main build `4c0a31a26fa2c2eec07ff64c4c68baae`. The TTARCH2 reader finds 102,136 NVN shaders. The targeted scan read one of 408 RomFS files and took 2.97 s versus 19.46 s for the full scan on Linux. All five tables and the shader packages matched byte for byte.

## Open

Startup logs a clear of unbound color target 1 once. Some character textures looked softer during an earlier short resume on the Qualcomm system driver. The busiest later scenes, later episodes, online modes and other builds were not tested.
