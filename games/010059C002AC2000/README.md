# Minecraft: Story Mode - The Complete Adventure
<!-- games table row: sdk=0.12.17 | engine=Telltale Tool -->

## Status

The earlier Turnip run covered 615.9 seconds in Episode One, including the
treehouse, inventory, two chests and training. SurfaceFlinger measured 16.669 ms
median and 66.683 ms maximum between presents. Peak PSS was 1.08 GiB.

## Tested on

AYN Thor, Snapdragon 8 Gen 2 (Adreno 740), 12 GB, Android 13, Turnip 27.0.0-R2.
A separate short stock Qualcomm check (69e13475cb) resumed the Episode One checkpoint.

## Builds

Base 1.0.0, main `c030115577de4703e8bdcf85eccf440f`. The Telltale reader
in #1647 found 2,695 shaders. On Linux, full and targeted splits took 9.27 s
and 0.99 s. The four tables and generated shader packages matched byte for byte.

SDK 0.12.17 needs the legacy thread-stack relocation. The game checks for
NVN major 52 and minor 32 or later. Treating the zero major as an unknown
SDK returns 55.15 and aborts graphics initialization.

## Open

The stock spot check showed softer character textures. The Turnip replay
still logged `nvnDeviceWaitForError` lookups and an unbound color clear.
The earlier long run logged some audio underruns. Their audibility, later
episodes, online play and a long run on the merged runtime remain unchecked.

## Android smoke route

The `episode-one-treehouse` seed is a copy of the Episode One autosave. The route advances from the title into the treehouse conversation. With the shared SDK correction and legacy stack support, Thor on Turnip 27.0.0-R2 reached dialogue and NVN frame 6,600 in 116 seconds. The log shows that the legacy allocator relocation ran before the worker threads started.
