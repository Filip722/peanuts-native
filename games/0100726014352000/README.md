# Diablo II: Resurrected
<!-- games table row: sdk=11.4.3 | engine=Blizzard D2R, FMOD -->

## Status

Offline play is verified with Legacy graphics on 1.0.34.0. The unpatched control reached the title and stopped at "Failed to authenticate" from a fresh save. The same Android host and shader pack with the exact-build offline rule opened the menu and created an offline Barbarian. The patch changes only the game's local offline eligibility check. It does not enable online play or add DLC.

Use ZL + Minus once in gameplay to switch to Legacy graphics. Remastered graphics are not supported by this run: characters can be black silhouettes and the background can show bright blocks or corrupt textures. The opening cinematic also showed subtitles against black. Keep game-owned presentation.

## Tested on

AYN Thor, Snapdragon 8 Gen 2, Adreno 740, 12 GB, Android 13. Turnip 27.0.0-R2 passed 633.56 seconds of active Legacy play in the Rogue Encampment and Blood Moor with a fresh local character. Verified movement, automap, attacks on Fallen and Quill Rats, experience, loot, a healing potion, and Save and Exit. SurfaceFlinger median 33.372 ms, p99 33.386 ms, slowest 33.395 ms. Peak sampled game PSS was 3612.3 MiB.

The progressed offline save reloaded on Turnip after restarting the app. A separate 31.45-second display-interval probe showed 16.682 ms median, 16.689 ms p99, 16.692 ms slowest, and 3422.0 MiB peak game PSS. A one-second stick input reached the same camp torch position as at 30 fps. This did not verify combat or game speed at 60 fps. The profile keeps game-owned timing.

Qualcomm system Vulkan 1.3.128 (69e13475cb) reached the title, then returned device lost during the transition before the saved character could be reloaded. No stock-driver gameplay is claimed.

## Builds

Switch 1 update 1.0.34.0 (v2228224), title `0100726014352000`, main `db0507f36b84200ac05f75d76ed5026f`, SDK 11.4.3. No separate DLC was loaded. The two expected-word checks are restricted to this main build. The offline rule is adapted from [NxNative](https://github.com/seedds/nxnative/commit/6da6900e058ccb0c8c0fd3348246f0a5aa8a7316).

## Found on this game

The [CASC shader reader](https://github.com/igawa6/peanuts-native/pull/1798) produced 6,931 keys in the full scan. The targeted scan matched all four tables. All 10,517 Android SPIR-V modules validated. The profile's memory layout starts from NxNative's Mac measurements and was not retuned in this test.

## Open

Remastered lighting and the opening cinematic, later areas, the expansion, multiplayer, later game updates, and game speed at other frame rates.
