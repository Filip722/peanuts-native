# Minecraft Legends
<!-- games table row: build=1.18.19068.0 | sdk=14.3.0 | engine=RenderDragon -->

## Status

The base and 1.18.19068.0 update prepare together on Android. A 31m21s
offline custom-campaign run covered Overworld travel, resource gathering,
spawners and golems, ramp building, Piglin combat and a day/night cycle.
Game-owned presentation ran at about 60 fps (16.673 ms median, 16.681 ms
p99, 433.441 ms slowest, including autosaves). Sampled game PSS settled
near 3.3 GiB after combat and world streaming, peaking at 3,392 MiB.
The last reported virtual alias high-water threshold was +4.26 GiB
of 4.375 GiB, with up to 2.50 GiB mapped during the longer run.

## Tested on

AYN Thor, Snapdragon 8 Gen 2 / Adreno 740, 12 GB, Android 13. Turnip
27.0.0-R2 (Mesa 27.0.0-devel, git-2648b2059f, Vulkan 1.4.367) with an
empty Vulkan pipeline cache. Five audio underruns occurred at startup
and none later. The renderer reported no pipeline failures or device loss.

## Builds

Switch update 1.18.19068.0 (v720896), main build
`1269c1762052808d3f51637fcc614435`. The 1.18.11153.0 build
(`70cfe9de82f563656dbee48116c985b5`) remains listed. The 1,951 shader
keys cover 970 RenderDragon vertex/fragment pairs and 11 shaders from
main. The 7.595 s full scan and the 3.129 s targeted scan (106 of 453
RomFS files) produced identical tables. All 2,253 Android SPIR-V modules
validated.

## Open

Qualcomm Vulkan 1.3.128 (69e13475cb) rendered an incomplete title screen
on 1.18.11153.0 and did not reach gameplay. The system driver on
1.18.19068.0, online modes and later campaign progression are untested.
