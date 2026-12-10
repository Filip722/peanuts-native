# Brothers: A Tale of Two Sons (01000D500D08A000)

## Status

Switch 1 update 1.0.02 prepares and plays on Android with the separate guarded
dispatch fix in [#2513](https://github.com/igawa6/peanuts-native/pull/2513).
The route moved both brothers and their cart, crossed the wooden bridge,
climbed the rope, and reached the doctor and village. After the user cleared
the two-person crank, the replay swam under the stone bridge and climbed the
vines and terraces. It reached the village yard with the older brother.

The cold, native Turnip run used a single process, with two counted gameplay
windows of 14:42 and 15:47 (30:29 total). It excludes the crank stall and the
unmeasured handoff. The prologue delivered 681 SurfaceFlinger intervals
at 16.670 ms median, 16.676 ms p99, and 33.328 ms maximum. The later village
sample delivered 681 intervals at 16.664 ms median, 16.669 ms p99, and 33.331 ms
maximum. Game-owned pacing already reaches roughly 60 fps in these scenes,
so no frame-rate override or code patch is added.

## Tested on

AYN Thor, Snapdragon QCS8550 / Adreno 740, 12 GB class, Android 13,
Turnip 27.0.0-R2. Android Prepare and the PC full and targeted splits matched
the initial 982-key profile byte for byte. The phone scanned 2 of 231 RomFS
files. A separate fresh-save replay moved the cart and passed 17,700 host
frames at the 301-second checkpoint. That boot captured two GLSLC outputs
before input. The final full and targeted PC splits matched all 984 keys
including the two outputs, and the complete pack validated 1,054 Vulkan
modules. Normal Library Build on the combined Android test build based on
`24f42e1b109d` automatically captured both outputs and rebuilt the same map.
The targeted pass matched the final profile byte for byte. With a cold
Turnip cache, an empty save and baseline epoch 1, the recorded smoke moved
both brothers and the cart, and the final sample read 19,102 presents and
2,056,470 KiB PSS. There were no missing-shader or Vulkan device-loss lines.
One startup color-clear diagnostic was logged with no observed visual issue.
The captured shader outputs stay local.

PSS peaked at 2,118,334 KiB among four samples, including bridge and village
checkpoints. The NPDM's 39-bit address space gives a 64 GB virtual alias
reservation, separate from the 2.75 GB heap region. These are virtual ranges,
not resident memory.

## Builds

- 1.0.02 (v131072), main da9a24763ac1d536aed82508df498ccf.

## Open

The long run used native single-player control and did not test system
Qualcomm, two-player mode, later chapters, or audio by listening. The long
run used the initial 982-key pack. The final 984-key profile has the
current-build smoke above, not a second 30-minute session. The separate
rewriter change must land before this profile is ready for review.
