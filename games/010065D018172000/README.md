# Moving Out 2 (`010065D018172000`)

## Status

Switch 1 update 1.3.315 prepares on Android with the terminal IL2CPP tail-call fix in #2495. Thor completed training, drove through Packmore, and cleared Billie's Bungalow in 3:03 with all 14 required items and Assist Mode on. The uninterrupted cold-cache run lasted 30:02 from first player control, including scripted input gaps and the user handoff. The timed replay also tested doors, windows, and heavy furniture.

The game's own timing is 30 fps in the stage. At Game owned, the 339-interval SurfaceFlinger sample was 33.346 ms median, 33.356 ms p99, and 33.361 ms maximum. The job clock advanced 13 seconds in 13.337 s wall time. The separate 60 fps replay, after a restart, measured 681 intervals at 16.675 ms median, 16.680 ms p99, and 16.683 ms maximum. The same job clock advanced 13 seconds in 13.451 s wall time. The clock only displays whole seconds, so both results are consistent with 1x game speed. 60 fps is experimental display pacing, not a change to the game clock.


On the current 0.2.0-based test runtime the game reports interval 2 and a 60 fps menu selection cannot change presentation with the original profile. The profile now explicitly uses display pacing while the host limit still defaults to 30. With this row built into the isolated APK and no environment override, one Billie's Bungalow process measured 331 intervals at 33.339 ms median (p99 33.347 ms) on default and 674 intervals at 16.670 ms median (p99 16.676 ms) after selecting 60 live. The HUD advanced 14 seconds in 13.449 s and 13 seconds in 13.661 s wall time respectively, consistent with the resolution of the whole-second clock. The default 30 setting was restored.

## Tested on

AYN Thor (Snapdragon QCS8550, 12 GB class, Android 13), Turnip 27.0.0-R2. Android Prepare was from the exact game update, using the test rewriter with #2495. The PC full and targeted splits and the Android targeted split agree byte for byte on the 6,986-key profile. F.A.R.Tastic Four mounted under index 1 and its four characters appeared in the co-worker roster. The best stage result persisted after restart.

The 6 GiB virtual layout from Kaiyoti's #187 was retained; the opening allocator reserved a 3.14 GB region and the highest observed alias address after training was +5.26 GB of 5.38 GB. This is virtual headroom, not resident memory. PSS peaked at 2,213,476 KiB among the native run's 20 periodic samples and a final check at 2,196,558 KiB. The 60 fps replay sampled 1,952,222 KiB. There were two startup underruns per process and none in subsequent callback windows.

## Builds

- 1.3.315 (`v327680`), main `c552b6464e7348a7bb261a708b353137`, tested as the package build.

The Android-only smoke route was replayed from an empty isolated save: title and slot selection, training dialogue, then visible player movement in the tutorial. The host logged at least 4,800 frames by 168 seconds.

## Open

- Qualcomm system-driver, multiplayer, later-game routes, a longer 60 fps session, and listening-based audio assessment are not covered. The runtime logs an indirect-draw warning; no visual failure tied to it was observed in the tested scenes.

## Found on this game

- [Terminal IL2CPP method and context load before padding](https://github.com/igawa6/peanuts-native/pull/2495).
