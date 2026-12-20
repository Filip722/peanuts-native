# LEGO Bricktales
<!-- games table row: sdk=16.2.6 | engine=Unity 2021.3.30f1 -->

## Status

Android Prepare completes on 1.8.73. A fresh save reaches the park after Grandpa's letter. The player can walk through the entrance and around the fountain. The game controls pacing. It switches between present intervals 1 and 2, reaching 60 fps in the intro and 30 fps standing still in the park. In a fresh-save replay, the 300 frames ending at frame 3300 at the gate took 33.36 ms median and 45.25 ms maximum. The next 300 frames, walking through the gate, took 16.69 ms median and 33.52 ms maximum.

## Tested on

AYN Thor, Snapdragon 8 Gen 2, Adreno 740, 12 GB, Android 13, Turnip 27.0.0-R2. The 39-bit layout reserved a 64 GiB alias region and a 128 MiB heap. The park run mapped past 5 GiB of the alias range. Both audio channels were active in a 104 s capture of the intro and park.

The full and targeted desktop splits took 6.079 s and 5.023 s. All four tables matched for 15,734 shaders. Android Prepare scanned 57 of the 83 RomFS files.

## Builds

| Game version | System build | main build ID |
|---|---|---|
| 1.8.73 | v720896 | `870ccc38281b6a4c188b32b762668ad7` |

## Open

The system driver, other game versions and later worlds are untested. There is no forced frame rate. The profile keeps the survey's memory partition estimates for the smaller layout.
