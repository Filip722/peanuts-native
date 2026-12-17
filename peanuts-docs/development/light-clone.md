# A light clone

Three generated tables in every game's profile folder, `shader_map.tsv`, `shader_pairs.tsv` and `pso_manifest.tsv`, are most of what a
clone puts on disk. A clone without them is enough for work on the app, the engine, the tools and the docs. A full clone is 1,056 MB on
disk; the light one below is 230 MB (72 MB of it in `.git`). Checked with git 2.56 against GitHub, 2026-12-17.

## Cloning

```sh
git clone --filter=blob:none --no-checkout --branch dev https://github.com/igawa6/peanuts-native.git peanuts-native
cd peanuts-native
git sparse-checkout set --no-cone '/*' '!shader_map.tsv' '!shader_pairs.tsv' '!pso_manifest.tsv'
git checkout dev
```

`--filter=blob:none` makes a partial clone: it downloads the history without the files' contents, and git fetches a file's content from
GitHub when a command first needs it. The `sparse-checkout` patterns take every file but the three tables, wherever they are, so the
checkout never asks for them. `git status` then says "You are in a sparse checkout with 90% of tracked files present", and `git pull`
works as in any clone.

A clone that already has every file takes the same `git sparse-checkout set` line: the three tables leave the working folder. What
`.git` already holds stays, so such a clone went from 1,007 MB to 345 MB.

## What does not work in it

- Build kits: `scripts/kits.py build` and `equivalence` take a game's whole profile folder ([BUILD-KITS.md](BUILD-KITS.md)).
- The APK: `app/build.gradle` reads `shader_map.tsv` and `shader_pairs.tsv` of every game it is built for.
- The packer tools that read a game's tables, such as `packer/shader_split.py` and `packer/vk_android_build.py`.
- Six tests fail, and pass again with the full tree: `tests/test_runtime_shader_map.py`, `tests/test_profile_manifest.py`,
  `tests/test_kits_tools.py`, `packer/tests/test_android_games.py`, `packer/tests/test_android_shader_delta.py` and
  `packer/tests/test_pack_android_builds.py`.
- Adding or changing one of the three tables: `git add` refuses a path the patterns leave out ("outside of your sparse-checkout
  definition"). A new game's profile and a new shader split need the full tree.

## The full tree again

```sh
git sparse-checkout disable
```

It downloads the three tables of the commit that is checked out and puts them in place: about 1 GB on disk afterwards. The clone stays a
partial one, so a command that needs an older file's content still fetches it from GitHub then.
