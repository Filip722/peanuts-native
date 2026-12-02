# Mario Golf: Super Rush (`0100C9C00E25C000`)

Update 4.0.0 (`v262144`) over the base game. SDK 11.4.0 (2021), Camelot's engine on NintendoWare
(G3d / Vfx) and Pia 5.33, on NVN. Modules `main` and `sdk`; `subsdk0` (NintendoSDK_movie) is not
loaded because `main` takes nothing from it that the host does not supply. The whole game is one
Camelot CRA archive, `rom:/42`, and the code it runs is an 11.2 MB NRO that `main` packs into its own
data segment and hands to `nn::ro::LoadModule`.

## Status

Profile and shader split complete; not run on a device yet, so nothing here claims play. The first
run will say what SDK 11.4.0 needs (the host is tuned to SDK 16).

## Tested on

Nothing yet. The target is a Retroid Pocket 6 (QCS8550 / Adreno 740) on Turnip 27.0.0-R2 and on the
Qualcomm system driver.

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

All rows are the survey's estimates, not measured: the NPDM declares 16 MB of system resource
(virtual address memory) and `main` never sets a heap, so it maps its memory itself in a 5 GB block
with a 4.375 GB alias region (`mem_reserve 0x140000000`, `mem_alias 0x118000000`, `mem_stack
0x10000000`, `app_pool 0xCD500000`, `sys_resource 0x1000000`).

## Found on this game

- The boot stub: `main` packs the game's NRO in three parts in its data segment (entries
  `main+0xa54`, `+0xc84`, `+0xe9c`), each a backwards `raw ^ rotr8(next, 1) ^ key` stream (keys
  0x68/0x70/0x78, steps 0x0d/0x0e/0x0f), the size words carrying their own per-byte keys, the last
  part XORed with MT19937 (seed 0x76), then Camelot's LZ. Its decoded SHA-256 is the one `.nrr/nrr.nrr`
  registers. `dm/tools/boot_nro.py` decodes it; without the NRO the pack has no module to load.
- The archive: `rom:/42` is Camelot's CRA container in its 2021 layout, whose file table and
  scramble live in that NRO (`dm/gfx/tools/cra.py` `Index2021`). The shader split reads it through
  `DM_NRO_DIR` (or `nro_collect.py`'s collection at pack time).

## Open

- Not booted (see Status); SDK 11.4.0's NVN object sizes and service layouts are untested here.
- `nn::mii` (70 imports), `nn::ldn` and `nn::socket` are not exercised; on other titles Mii heads
  draw nothing without firmware.
- No companion exists for this title, so the second screen stays blank.
- The memory rows are estimates; the first device run measures them.
