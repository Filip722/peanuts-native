# LEGO The Incredibles (0100F19006E04000)

## Status

The Polish opening, first drill fight and all three street rescues ran on Android with the two Vulkan upload fixes. The game moves its 3D color table when leaving the drill. Without the volume mirror the street can turn red and green even when reloading the same street from a checkpoint looks normal.

The profile starts at 30 fps. Display pacing at 60 fps is experimental. In a short street test the game clock advanced 20 seconds during the same 20-second movement and jump sequence at both rates.

## Tested on

AYN Thor, Snapdragon 8 Gen 2, Adreno 740, 12 GB, Android 13, Turnip 27.0.0-R2. The volume fix was tested through the drill transition and all three rescues. The combined build was also tested from a copied street save. Polish speech, text and subtitles were checked. On the first language screen, select Polski.

## Builds

- 1.0.2 (v131072), main `414d247f3fd8084ebecb2de9c6b07f6e`. Full and targeted scans agreed on 14,269 NVN shader keys. The Parr Family Vacation Character Pack mounted during the run.

## Open

The draft needs both shared upload fixes and a baseline that enables the volume mirror before review. The stock driver, two-player play, later missions and selection of the add-on characters remain untested.
