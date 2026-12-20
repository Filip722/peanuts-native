# Unravel Two
<!-- games table row: sdk=6.4.0 | engine=PhyreEngine -->

## Status

Android Prepare matches all 2,629 shaders for 1.0.1. A new slot and Continue both reach Foreign Shore. In single player, the two Yarnys can hold up the branch for each other, cross the fence and reach the cave past the lighthouse.

This needs the Phyre compute and split KIT readers (#2561 and #3525) and the renderer fix in #3564. The latter preserves a compute write before the game reads the buffer count. Without it, Chapter 1 can crash in BufferGetAddress (#3098).

## Tested on

AYN Thor, Snapdragon 8 Gen 2, 12 GB, Android 13, Turnip 27.0.0-R2. Docked at the game's 30 fps. The game set a 2.98 GiB heap in a 3 GiB region. Android reserved 64 GiB of virtual address space for aliases under the 39-bit layout.

## Builds

| Game version | System build | main build ID |
|---|---|---|
| 1.0.1 | v65536 | `f04d4fe8bf580369c4a44a810645ece7` |

## Open

Switching from Graphics (1920×1080 at 30 fps) to Performance (1280×720 at 60 fps) in the game options left a black area across the lower left of the scene. Returning to Graphics restored the picture.

The 256 MiB fallback alias size is a survey estimate. Android uses the NPDM layout instead. Both fresh slots logged two short audio underrun bursts before player control. Local co-op, later chapters and the system driver are untested.
