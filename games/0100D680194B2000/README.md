# Pikmin 2

## Status

A new file reached Day 3 in the Valley of Repose. The Reds brought back the Courage Reactor and Utter Scrap. After saving at sunset, loading a copy of the Day 2 result returned to Day 3 with 52 Reds. On another run, the squad collected all three treasures in Emergence Cave. The cave exit save reloaded on the surface and carried 766 Pokos into Awakening Wood. Plus skips the opening movie with the completed-wait fix.

Game owned gave 30.00 fps on foot (33.35 ms median and 50.04 ms maximum on the display). The same inputs at 60 fps reached the same landmarks at 59.96 fps (16.68 ms median and 16.69 ms maximum). The landing sequence kept a 1/30 s step. In play 10 game seconds took 10.00 s at Game owned and 10.02 s at 60 fps.

## Tested on

AYN Thor (Snapdragon 8 Gen 2, Adreno 740, 12 GB, Android 13), Turnip 27.0.0-R2.

Two temporary locks cover audio work that can overlap on the host. A loading thread read the second buffer before the audio thread initialized it (`main+0x3dbfe4`). Even the extra same-core scheduler check missed a start. The buffer lock passed six launches, three with that check off. The profile uses normal scheduling.

On Day 2 a simultaneous list update crashed at `main+0x3f03bc`. A diagnostic pause of 0.5 ms during an append reproduced the same call stack. With the queue lock and the same pause, the replay reached 30 Reds with 38 waits, no simultaneous access and no unmatched exit at the last counter sample. The pause and counters are absent from this profile.

The audio timer can also mute queued sound on a single late wake. Three 256 ms gaps appeared in a 48-minute run. A separate delay test reproduced the same gap length. The build-specific workaround still corrects a short delay, but keeps full mute recovery for startup and a delay of one audio period (17.48 ms) or more.

## Builds

1.1.0 (v65536), main `9a257fab83444214ed6a9197000662a6`, over the base game. Hagi generates SPIR-V at run time, so there is no NVN shader file to target or pipeline key list from the NVN replay. The 39-bit layout gives the 4 GiB alias mapping room at +0.06 GiB. The game requested a 2.64 GiB heap in a 2.75 GiB region.

The Android frame-rate choices are Game owned and 60 fps. The rows use [Hazerou's timing reference](https://github.com/ChanseyIsTheBest/NX-60FPS-RES-GFX-Cheats/tree/main/titles/0100D680194B2000) for this build. The opening movie and the observed landings stay at 30 fps. A cap on every value above 72 also held Awakening Wood at 30 fps on foot. The profile matches the movie (9) and the two landings (73 and 87) individually, leaving gameplay at 69–70 in the Valley and 83–84 in the Wood free to run at 60 fps. Gameplay changes the presentation interval, the time step and its scale together.

## Open

Other updates, later areas, multiplayer and the Qualcomm system driver have not been tested.
