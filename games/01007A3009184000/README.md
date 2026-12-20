# Princess Peach: Showtime!
<!-- games table row: sdk=15.3.2 | engine=Unreal Engine 4.27 -->

## Status

Android Prepare completes for 1.0.0. Entering the lobby needs the Unreal allocator change in #1607. On dev 60484245 without it, both launches stopped before the intro in GameThread (main+0x5788b70 and main+0x57899bc). The reads were 0x28 and 0x40 past 64 KiB boundaries.

With #1607 and #3564 (including storage texel buffers), a launch with an empty pipeline cache reached the Sparkle Theater. After the opening movie, Peach could walk from Toad to the poster on the right. The launcher defaults to 60 fps. Three seconds of movement from the right wall reached the same stair edge at 30 and 60 fps.

The lobby samples below are complete 300-frame host windows after the cap change. Each row gives the window with the slowest frame at that setting. The host changed Unreal's rhi.SyncInterval.

| Selected cap | Observed fps | Window ending at frame | Median ms | Slowest ms |
|---|---|---|---|---|
| Game owned | 30 | 12300 | 33.94 | 50.59 |
| 60 | 60 | 6300 | 16.68 | 29.43 |
| 45 after 30 | 30 | 8700 | 33.69 | 51.71 |
| 40 after 45 at 30 | 30 | 9300 | 33.74 | 51.54 |
| 45 after 60 | 60 | 14100 | 16.67 | 25.26 |
| 40 after 60 | 60 | 15000 | 16.66 | 32.58 |
| 30 | 30 | 7500 | 33.78 | 50.91 |
| 20 | 20 | 10500 | 50.11 | 86.07 |
| 15 | 15 | 11400 | 66.62 | 73.94 |

## Tested on

AYN Thor, Snapdragon 8 Gen 2, Adreno 740, 12 GB, Android 13, Turnip 27.0.0-R2, docked. Unreal reserved 62 GiB inside the 64 GiB alias region. The game used about 0.01 GiB of its 128 MiB guest heap. Unreal also allocated memory from the host heap.

The full and targeted splits took 24.336 s and 21.314 s with independent decoding of both Unreal archives. All four tables matched for 56,594 shaders. Android Prepare needed no other RomFS files. Both channels had nonzero audio samples in the lobby run.

## Builds

| Game version | System build | main build ID |
|---|---|---|
| 1.0.0 | v0 | `928efe2954f680557b8b3839481c97db` |

## Open

The profile needs both shared changes. With only #1607, Turnip can lose the device at the opening curtains. The game writes indirect dispatch counts to a storage texel buffer. On frame 145 the renderer skipped that write and issued two indirect dispatches from the same buffer (see #3564).

The quick menu offers 40 and 45 fps, but neither selection changed the previous 30 or 60 fps rate in the lobby. The host kept the previous sync interval (see #3085). The 15 fps walk stopped short of the stair edge. An independent game clock, later stages, other versions and the system driver remain unchecked.
