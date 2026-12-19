# SpongeBob SquarePants: The Cosmic Shake
<!-- games table row: sdk=14.3.0 | engine=Unreal Engine 4 -->

## Status

Android Prepare translated all 10,998 NVN shaders identified by the desktop scanner. The full split took 4.794 s and the targeted split took 5.227 s. All five tables matched byte for byte with zero errors. The targeted pass used the decoded Unreal shader archives and skipped the raw scan of 10 RomFS files.

The update contains Polish text and voice localization catalogues and a Polish dialogue asset tree. The local package includes the Costume Pack (`01009FB0172F5001`) with its own RomFS payload.

## Tested on

AYN Thor, Android 13, Turnip 27.0.0-R2. The language settings showed Polish for both text and audio, with subtitles enabled. I reloaded an autosave, equipped the jellyfish costume from the Costume Pack, cleared the truck jump with a running start and finished Sandy's cleanup. After returning to Patrick I reached flooded Bikini Bottom and collected three jellies.

On the first cold launch, background pipeline compilation left black silhouettes on the title screen and in the movie. By frame 3,600 the renderer had skipped 18,020 draws. The profile recommends compiling pipelines on demand. A second cold start at 30 fps rendered both scenes in colour, with a 2.9 s stall on first load. I then switched to 60 fps and reached Karen. The extended run used background pipelines.

The game runs at 30 fps by default. Selecting 60 changes Unreal’s `rhi.SyncInterval` from two refreshes to one on the game and render threads. After respawning, three seconds of forward movement at each rate ended at the same spot near Patrick’s house. Ten seconds of movement also reached the same patch of reeds.

## Builds

- 1.0.7 (`v458752`), main `f712547c68c66a0a32b25e597c63886a`. This is the package build. Unreal Engine 4, Nintendo SDK 14.3.0, 64-bit executable and NVN graphics. The NPDM declares a 39-bit guest address space and 80 MiB of system resource memory. On Thor, `main+0x128042c` requested 62 GiB starting 64 MiB into the 64 GiB alias region.

## Open

System driver and later worlds remain unchecked.
