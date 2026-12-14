# The Smurfs Mission Vileaf

## Status

Android bring-up with the EGL presenter, desktop GLSL translation and depth attachment fixes. On a fresh save, the Polish menu leads to the village outskirts. The route chooses the first slot and easy difficulty, skips the opening and walks to Farmer at the bridge. The longer run crossed the bridge, used the Smurfizer, fought mushrooms and reached the platforms near the dam.

## Tested on

AYN Thor, Android 13, Snapdragon 8 Gen 2, Adreno 740, 12 GB. The launcher selected Turnip 27.0.0-R2 for Vulkan. EGL used the system Qualcomm OpenGL ES 3.2 driver V@0676.53. The test requested Polish with `DM_LANG=pl`. Menus, objectives and subtitles were in Polish.

- Android Prepare built the pack with the Preorder Bonus mounted. There are no NVN shaders to translate. The game compiles its GLSL at runtime.
- Game owned, cold cache, earlier integration on d5d0f9c6. From player control at 80 seconds, SurfaceFlinger recorded 108,079 intervals over 1,805.62 seconds at 59.86 fps. Median 16.67 ms, p95 16.68 ms, p99 16.68 ms, longest 350.12 ms. These figures exclude 7.24 seconds missed when the recorder restarted. The game continued running.
- The host reported a 3.14 GB heap in a 3.25 GB region. The 39-bit layout reserved a 64 GB alias region. Across 25 process samples the first, peak and last PSS were 519,297, 1,896,807 and 1,889,731 KiB.
- A fresh replay on 7c57a85b with the revised shader translator and depth guard reached the conversation at the bridge. The 30-minute run used the earlier translator.
- The stereo recording had no interval of 50 ms or longer below 2 units RMS during gameplay. The playback device reported two underruns during startup and two more of 14.9 and 4.9 ms later.

## Builds

1.0.19.1 (v262144), main `bbbbb9891f01415e684a289206e35c2a`, SDK 10.4.1. Only this update was tested. The profile uses the game's own pacing.

## Open

The presenter and both GL changes must land first. The GL loader reports two unsupported extension queries and its forwarding table limit. These also appeared before the changes. Later levels, co-op and the bonus content itself remain unchecked.
