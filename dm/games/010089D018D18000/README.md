# We Love Katamari REROLL + Royal Reverie

Switch update 1.0.2, SDK 14.3.1, Unity 2021.3.16f1 IL2CPP with FMOD and NVN graphics. Modules: `main`, `subsdk0` and `sdk`.

## Status

From a new save, cleared the rolling tutorial, including climbing the platform and wall and rolling up Ace. Then played four measured attempts of the first timed stage, **As Large As Possible 1**, for a total of 606.94 seconds of active stage time. Verified rolling, pickups, growth, countdown and return to Select Plaza with a saved tutorial clear. Did not reach the 15 cm target.

Game owned held 30 fps (present interval 2) on Turnip, with median 33.336 ms, p99 33.349 ms, slowest 33.359 ms and peak sampled process PSS 2,872.0 MiB. The stage timer fell from 56 to 7 seconds across the final 48 seconds of observation.

A temporary 60 Hz display-pacing override reached 60 fps (median 16.665 ms, slowest 16.675 ms), but the room clock hand advanced 56 degrees in 10.3 seconds versus 28 degrees in 10.4 seconds at the original rate. Keep Game owned at 30 fps.

## Tested on

AYN Thor, Snapdragon 8 Gen 2 (Adreno 740), 12 GB, Android 13. Turnip 27.0.0-R2 (git-2648b2059f) was used for the rolling route. Qualcomm system Vulkan 1.3.128 (69e13475cb) reloaded the same tutorial-clear save and passed 24.7 sampled seconds of stage play at 30 fps (median 33.340 ms, slowest 33.353 ms), including collecting a jigsaw piece.

## Builds

| Update | System build | main build ID |
|---|---|---|
| 1.0.2 | v65536 | `e32265e56ee025fbcf364d140bd35f05` |

The package build is v65536. The full (5.421 s) and targeted (7.118 s) scans find the same 8,245 shaders, and their map, facts, shader pairs and pipeline pairs match byte for byte.

## Memory

The survey's 4.375 GiB alias exhausted virtual address space after the initial logos. Unity faulted while adding a 2 MiB pool near null (`main+0x8804b4`, fault `0x1fffe0`). The 7.375 GiB alias passed that spot and advanced past +6 GiB in live use. The 8 GiB reservation extends the alias without changing the app pool, stack or heap size from the initial survey.

## Open

Later stages, Royal Reverie, multiplayer and companions were not tested.
