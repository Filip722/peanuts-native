# PAW Patrol Dino World

## Status

The desktop scanner found 7,708 NVN shaders. The full split took 5.103 s and the targeted split took 1.808 s. Both produced all five tables byte for byte with zero errors. The targeted pass used the Unreal shader archives and skipped the raw RomFS scan.

Polish menus, subtitles and instructions appeared with Polish selected as the system language. The update includes the Polish dialogue bank.

## Tested on

AYN Thor, Snapdragon 8 Gen 2, Android 13, Turnip 27.0.0-R2. Android Prepare translated all 7,708 shaders. From an empty save, walked Ryder up the canyon, jumped the log, cooled the springboard, changed pups, repaired a second springboard, broke the rocks and reached camp and the waterfall.

## Rendering

With an empty pipeline cache and background pipelines on, the first canyon stayed nearly white behind the HUD. The log counted 8,252 draws skipped waiting for pipelines by frame 3,600. Turning background pipelines off restored the scene from the first run, at the cost of pauses during the first level load. The profile recommends this setting.

## Frame rate

The game uses two refresh intervals. The optional 60 fps target changes Unreal's rhi.SyncInterval from two to one on the game and render threads. Ten seconds of forward movement at 30 and 60 reached the same first marker. During the camp cutscene the 60 fps run sometimes fell below target. The smoke route assumes the default 30 fps.

## Builds

- 1.0.3 (v196608), main `b0c003405821082c3e5629629a1ea756`. Unreal Engine 4, FMOD, Nintendo SDK 20.5.28, 64-bit NVN.

## Open

The 60 fps run ended about 28 minutes after gaining control. After the camp conversation and a swim as Zuma, the game stopped on land in the rendering thread (`RHIThread`, `main+0x13a08a4`, read from `0x9c`). The cause is open. A copy of the autosave loaded at camp and crossed the water at 30 and 60 fps. Keep 30 as the default.

Grass looked black in the camp conversation and green in free play immediately afterwards. The system driver and later missions are unchecked.
