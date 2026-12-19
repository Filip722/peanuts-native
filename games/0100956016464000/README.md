# Kao the Kangaroo
<!-- games table row: sdk=12.3.11 | engine=Unreal Engine 4, FMOD -->

## Status

On AYN Thor with Turnip 27.0.0-R2, 1.5 reaches Walt's Dojo. The 60 fps run crossed the broken bridge and opened the chest off the side path. The level timer showed 30:03 and 113 coins. Later levels and the add-on costumes remain untested.

## Builds

Update 1.5 (v327680) uses Unreal Engine 4, FMOD and NVN. The NPDM declares a 39-bit address space and 80 MiB of system resource memory. The game requests 62 GiB near the start of the alias region, so the profile gives it 64 GiB.

## Add-ons

The base and update contain 19,389 unique shaders. Summer Drip shares all 163 of its keys with the game. VIP and Yooka X Kao each add 22 optional keys. Android Prepare found 19,433 shaders with all three installed and the add-on reader from #2966. None failed or went missing.

## Picture and frame rate

With asynchronous pipelines the title menu showed a near-white background on a cold start. With synchronous pipelines the village and windmill rendered at both 30 and 60 fps. Compiling pipelines on demand can stall the first visit to a scene.

The game runs at 30 fps by default. The optional 60 fps mode uses the host's Unreal sync interval control on both the game and render threads. The level timer advanced from 15:52 to 19:40 in about 228 seconds of unpaused play.

## Language

With DM_LANG=pl the menus, tutorial signs and subtitles appeared in Polish. The game's language list omits Polish, so the launcher's automatic choice may fall back to English.

## Tested on

AYN Thor, Snapdragon 8 Gen 2, Adreno 740, Android 13, 12 GB, Turnip 27.0.0-R2. The 30 fps smoke averaged 29.57 fps from seconds 82 to 114. At 60 fps the display averaged 58.83 fps from first control to the final pause. Peak PSS was 3,372,163 KiB.

## Open

Three display gaps exceeded a second in the first four minutes. The longest was 8.05 seconds. The two audio outputs logged 135 and 229 ms of padding including startup. The system driver remains untested.
