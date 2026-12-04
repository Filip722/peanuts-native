# Katamari Damacy REROLL

Switch update 1.2, SDK 5.4.0, Unity 2018.1.2f1 IL2CPP and NVN graphics. Modules: `main`, `subsdk0` and `sdk`.

## Status

Cleared both controller tutorial pages and reached the first room on Earth. Five active rolling windows on Turnip totaled 628.42 seconds, with movement, turns, item pickups and changes in ball size. Game owned held 30 fps (median 33.347 ms, p99 33.361 ms, slowest 33.370 ms). Peak sampled process PSS was 2,292.1 MiB. No freeze or crash in the final run.

A temporary display-paced test on Turnip reached 60 fps (median 16.674 ms, slowest 16.684 ms). The same 1.25-second forward input from the first room spawn moved the ball farther than at the original rate, as seen against the bowls, dice and red pushpin. No 60 fps setting is offered.

## Tested on

AYN Thor, Snapdragon 8 Gen 2 (Adreno 740), 12 GB, Android 13, Turnip 27.0.0-R2 (git-2648b2059f). Qualcomm system Vulkan 1.3.128 (69e13475cb) also passed the tutorial and first room, with 30.02 seconds of recorded rolling at the original rate (median 33.356 ms, slowest 33.371 ms).

## Builds

| Update | System build | main build ID |
|---|---|---|
| 1.2 | v131072 | `b528b17ad9c71f4186a02a34622397b7` |

The full split (6.049 s) and the targeted split (8.405 s) found 7,212 shaders. The map, facts, shader pairs and pipeline pairs matched byte for byte.

## Memory

The initial profile reported 64 MiB in use, but the loaded modules occupied 98 MiB. The game used that report to size its heap. Its request for `0xc9400000` exceeded the application pool once the modules were counted. The game later aborted via its own observer at `main+0x102be94`; the launcher showed a CPU instruction error. Reporting 104 MiB in use preserves the application pool and gets the same accepted `0xc6c00000` request as the Thor budget probe. The game reserves the same virtual regions as the initial survey.

## Stream buffer

After fixing the heap, the first room still froze at the King's load dialogue. Thread snapshots showed the main and graphics worker waiting on consecutive condition waits with no Vulkan work queued. The worker waited under `main+0x159e4cc`, just after the reader's sleeping flag and write-position recheck. This build uses the same [Unity stream handshake](../../../docs/reference/threads.md#unitys-stream-buffer-handshake-loses-a-wake-up-on-apple-cores) as other Unity 2018 games. The Unity 2018 finder matched all eight original sites and 86 additional inlined release-then-load pairs in the 1.2 executable. Use load acquire at those 94 sites. The rewriter checks the original instruction at every site and applies the cuts only to the 1.2 main build. The same transition reached the room using the rebuilt pack.

## Open

Later stages, multiplayer and companion support were not tested.
