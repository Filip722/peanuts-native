# Bayonetta Origins: Cereza and the Lost Demon
<!-- games table row: sdk=13.3.2 | engine=PlatinumGames -->

## Status

Android Prepare completes on 1.0.0. A new game reaches the opening path and Cereza can cross to the first stone platform. The game controls pacing at 30 fps in this scene. In the 300 frames ending at frame 2400 on a fresh-save replay, the median frame took 33.34 ms and the slowest 42.71 ms.

Forcing one frame per display tick changes movement speed. The same stick directions held for 4.0, 7.2 and 5.5 seconds ended on the first platform at 30 fps and triggered the encounter at the gate at 60 fps. The profile keeps the game's own timing.

## Tested on

AYN Thor, Snapdragon 8 Gen 2, Adreno 740, 12 GB, Android 13, Turnip 27.0.0-R2. The 39-bit layout reserved a 64 GiB alias region. The game requested a 3.11 GiB heap in a 3.25 GiB region. The Android rewrite sets the reported used memory to 100 MiB. Both audio channels carried samples in a 139 s capture.

The full and targeted splits took 18.587 s and 4.470 s. All four tables matched for 7,661 shaders. Android Prepare scanned two of the 231 RomFS files.

## Builds

| Game version | System build | main build ID |
|---|---|---|
| 1.0.0 | v0 | `a1ce2940d813acaba84073fdcc103d09` |

## Open

Other versions, the system driver and later chapters remain untested. The memory reservation and alias sizes for the smaller layout remain survey estimates.
