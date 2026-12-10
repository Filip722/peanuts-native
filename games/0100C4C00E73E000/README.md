# Moving Out (0100C4C00E73E000)

## Status

Switch 1 update 1.0.6 and both bundled add-ons prepare and play on Android
with the targeted add-on shader discovery fix in [#2488](https://github.com/igawa6/peanuts-native/pull/2488).
Employees of the Month and Movers in Paradise were both mounted by the
current build. An earlier bring-up also confirmed the add-on roster and
the island access screen.

The game-owned Turnip R2 session counted 30:43.78 over three in-job windows,
excluding loading screens, pauses and a furniture stall. Holly's Home was
completed with all 14 items in 9:37.91 with physical-controller assistance.
The run also traversed the Pepperoni Palace interior, frontage and yard
and moved furniture there. Pepperoni Palace was not cleared.

## Tested on

AYN Thor, Android 13, Turnip 27.0.0-R2, runtime base `585dca82f7ee`.
At the game-owned cap, the first 341 present intervals had median 33.317 ms,
p99 33.326 ms and max 33.328 ms. A second 341-interval sample was 33.318,
33.327 and 33.329 ms. Largest PSS of the two current samples was 1,811,103 KiB.
The native log had no missing-shader or red runtime diagnostic line.
It reports NVN depth mode near=0 and an alias watermark of +3.21 GB in
the 4.38 GB virtual region.

A separate experiment selected the optional 60 fps cap on this exact build
and loaded Pepperoni Palace. It recorded about 60 fps, but UnityGfxDeviceWorker
then faulted in the guest main (`main+0x1bc2bdc`). No 60 fps option is included
until this is explained and retested.

## Builds

- 1.0.6 (v393216), main cb3172ed0c3bc646bfdf0451cba8a178.

## Open

The game profile depends on the Android Prepare change in #2488. The native
proof uses one controller and Assist Mode. Stock Qualcomm, multiplayer,
and later island stages were not tested. A fresh scripted smoke route for
the final profile remains to be verified.
