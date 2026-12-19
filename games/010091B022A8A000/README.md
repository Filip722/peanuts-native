# PAW Patrol Dino World
<!-- games table row: build=1.0.3 (provisional) | sdk=20.5.28 | engine=Unreal Engine 4, FMOD -->

## Status

The desktop scanner found 7,708 NVN shaders. The full split took 5.103 s and the targeted split took 1.808 s. Both produced all five tables byte for byte with zero errors. The targeted pass used the Unreal shader archives and skipped the raw RomFS scan.

Polish menus, subtitles and instructions appeared with Polish selected as the system language. The update includes the Polish dialogue bank.

## Tested on

AYN Thor, Snapdragon 8 Gen 2, Android 13, Turnip 27.0.0-R2. Android Prepare translated all 7,708 shaders. From an empty save, walked Ryder up the canyon, jumped the log, cooled the springboard, changed pups, repaired a second springboard, broke the rocks and reached camp and the waterfall.

## Rendering

With an empty pipeline cache and background pipelines on, the first canyon stayed nearly white behind the HUD. The log counted 8,252 draws skipped waiting for pipelines by frame 3,600. Turning background pipelines off restored the scene from the first run, at the cost of pauses during the first level load. The profile recommends this setting.

On Thor with an empty cache, Turnip prepared all 517 pipeline keys from the camp resume run in 20.2 seconds and 1,335 shader programs in 25.1 seconds. The smoke route accounts for this startup work before the first frame and captures the canyon again at 169 seconds. The source profile does not include a binary seed.

## Frame rate

The game uses two refresh intervals. The optional 60 fps target changes Unreal's rhi.SyncInterval from two to one on the game and render threads. Ten seconds of forward movement at 30 and 60 reached the same first marker. During the camp cutscene the 60 fps run sometimes fell below target. The smoke route assumes the default 30 fps.

## Builds

- 1.0.3 (v196608), main `b0c003405821082c3e5629629a1ea756`. Unreal Engine 4, FMOD, Nintendo SDK 20.5.28, 64-bit NVN.

## Open

Prewarming reduced the longest frame during the canyon walk from 350 ms to 72 ms in two cold runs (frames 3,301 to 3,600). Loading still paused for 845 ms at frame 1,636 with no new pipelines or shader libraries.

With 60 fps selected from launch, I resumed a copy of the camp autosave, swam as Zuma and returned to land twice without a crash. This was a short replay. In the camp area the game still ran below the optional 60 fps target. The system driver, the camp conversation on this build and later missions are unchecked.
