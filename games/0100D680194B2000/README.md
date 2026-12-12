# Pikmin 2

## Status

A new file reached the Valley of Repose. Olimar and Louie reunited, recovered the Courage Reactor and saved at the end of Day 1. Reloading Day 2, the Reds collected pellets and grew from 20 to 30. Plus skips the opening movie with the completed-wait fix.

Game owned gave 900 frames in 30 s on foot (33.36 ms median, 50.04 ms maximum on the display). At 60 fps the same inputs reached the same landmarks, with 1,801 frames in 30 s (16.67 ms median, 16.68 ms maximum). The landing sequence kept a 1/30 s step. The game returned to 1/60 s and a scale of 1 in play.

## Tested on

AYN Thor (Snapdragon 8 Gen 2, Adreno 740, 12 GB, Android 13), Turnip 27.0.0-R2.

Two temporary locks cover audio work that can overlap on the host. A loading thread read the second buffer before the audio thread initialized it (`main+0x3dbfe4`). Even the extra same-core scheduler check missed a start. The buffer lock passed six launches, three with that check off. The profile uses normal scheduling.

On Day 2 a simultaneous list update crashed at `main+0x3f03bc`. A diagnostic pause of 0.5 ms during an append reproduced the same call stack. With the queue lock and the same pause, the replay reached 30 Reds with 38 waits, no simultaneous access and no unmatched exit at the last counter sample. The pause and counters are absent from this profile.

## Builds

1.1.0 (v65536), main `9a257fab83444214ed6a9197000662a6`, over the base game. Hagi generates SPIR-V at run time, so there is no NVN shader file to target or pipeline key list from the NVN replay. The 39-bit layout gives the 4 GiB alias mapping room at +0.06 GiB. The game requested a 2.64 GiB heap in a 2.75 GiB region.

The Android frame-rate choices are Game owned and 60 fps. The rows use [Hazerou's timing reference](https://github.com/ChanseyIsTheBest/NX-60FPS-RES-GFX-Cheats/tree/main/titles/0100D680194B2000) for this build. The movie and the landing stay at 30 fps. Gameplay changes the presentation interval, the time step and its scale together.

## Open

Other updates, later days, multiplayer and the Qualcomm system driver have not been tested.
