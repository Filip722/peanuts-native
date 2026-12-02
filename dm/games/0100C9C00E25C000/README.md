# Mario Golf: Super Rush (`0100C9C00E25C000`)

Update 4.0.0 (`v262144`) over the base game. SDK 11.4.0 (2021), Camelot's engine on NintendoWare
(G3d / Vfx) and Pia 5.33, on NVN. Modules `main` and `sdk`; `subsdk0` (NintendoSDK_movie) is not
loaded because `main` takes nothing from it that the host does not supply. The whole game is one
Camelot CRA archive, `rom:/42`, and the code it runs is an 11.2 MB NRO that `main` packs into its own
data segment and hands to `nn::ro::LoadModule`.

## Status

Plays on a device: the opening movie decodes, the title screen comes up, a course loads and a match
runs (about 7 minutes in the first session, no crash). Turnip 27.0.0-R2, no settings changed. The
system driver has not been run yet.

## Tested on

Retroid Pocket 6 (QCS8550 / Adreno 740), Android 13, Turnip 27.0.0-R2 (Mesa 27.0.0-devel
`git-2648b2059f`), build `57be140cd915`: the intro movie, the title screen, a course load from the
aerial view and a match.

## Frame rate

- Play (a course, a match): 59.9 fps presented (60 Hz, interval 1 for 100 % of frames); frame time
  p50 16.56 / p95 20.61 / max 25.74 ms; GPU busy p50 6.6 / p95 11.7 ms; 348 draws a frame; the
  replay's recording 9.0 ms a frame (8.4 ms of it CPU).
- The intro movie: 60 fps (the game's own present interval; the movie holds the frame step off).

## Builds

- `v262144` (4.0.0): `main=c83882f4352bc4d9bba8e0907a414c46`,
  `subsdk0=535249a546887cac875a099e9c8ef367`, `sdk=b39add63421be525d352e576dab438d3`

## Shaders

- `shader_split.py` over 4.0.0: 25,270 shaders (compute 43, domain 3, geometry 104, hull 3, pixel
  16,980, vertex 8,137); sources model 16,343, ssgsystem 5,383, effect 3,231, shader 168, layout 105,
  main 40. The BNSH / BAHS are inside `42` (25,230) and in `main` (40); the RomFS has no BNSH at its
  top level.
- Full split with `DM_SPLIT_FILES`: 9.94 s over the game's 3 files. Targeted split
  (`DM_SPLIT_TARGETED=1`): 10.20 s, and its four tables match the full split's byte for byte.
  `shader_files.tsv` names one file (`42`).

## Memory

The rows are the survey's estimates, not measured: the NPDM declares 16 MB of system resource
(virtual address memory) and `main` never sets a heap, so it maps its memory itself in a 5 GB block
with a 4.375 GB alias region (`mem_reserve 0x140000000`, `mem_alias 0x118000000`, `mem_stack
0x10000000`, `app_pool 0xCD500000`, `sys_resource 0x1000000`). The first run's Vulkan memory reached
2.36 GB at the heaviest (placed pools 472 MiB, images 956 MiB in 21,948, scratch 928 MiB).

## Found on this game

- The engine is an NRO the game loads itself (`nro0`, SHA-256 `d5dc317e…f31c14`); `main` has no
  movie imports at all, they are the NRO's, which is why the profile must load `subsdk0` (see the
  boot-stub entry below).
- The movie: the engine builds its decoder through `movie::Decoder::C2(DecoderType, DecoderOutputFormat,
  DecoderMode, int)`, the SDK 11 base-object constructor with the priority argument; the host hooked
  only the SDK 4 overloads, so the SDK built its own decoder and the host's `Configure` then called an
  uninitialised `MediaData::FindInt32` (a null call at `h_movie_Configure`). The overload is hooked in
  `dm/host/hle_movie.c`.
- The boot stub: `main` packs the game's NRO in three parts in its data segment (entries
  `main+0xa54`, `+0xc84`, `+0xe9c`), each a backwards `raw ^ rotr8(next, 1) ^ key` stream (keys
  0x68/0x70/0x78, steps 0x0d/0x0e/0x0f), the size words carrying their own per-byte keys, the last
  part XORed with MT19937 (seed 0x76), then Camelot's LZ. Its decoded SHA-256 is the one `.nrr/nrr.nrr`
  registers. `dm/tools/boot_nro.py` decodes it; without the NRO the pack has no module to load.
- The archive: `rom:/42` is Camelot's CRA container in its 2021 layout, whose file table and
  scramble live in that NRO (`dm/gfx/tools/cra.py` `Index2021`). The shader split reads it through
  `DM_NRO_DIR` (or `nro_collect.py`'s collection at pack time).

## Open

- The system driver is not run yet; only Turnip 27.0.0-R2 is.
- The first course load shows black or garbled textures for a moment. The log has
  `[RED] vk: linear texture serial 25591 (format 0x26, row 4096) cannot be copied back into its
  storage`: the game GPU-writes a 1024x1024 linear texture and reads it back on the CPU, and the
  copy-back is refused (the pool's generation changed, or the storage's range or alignment did not
  allow the copy). The course is drawn correctly after it.
- Face buttons follow the controller's labels: with an Xbox pad, A/B and X/Y are swapped against the
  Switch layout until Button mapping (Game settings) is reset to its positional default.
- `nn::mii` (70 imports), `nn::ldn` and `nn::socket` are not exercised; on other titles Mii heads
  draw nothing without firmware.
- No companion exists for this title, so the second screen stays blank.
- The memory rows are estimates; the first run measured Vulkan memory only.
