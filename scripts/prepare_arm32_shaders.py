"""Private ARM32 shader build. Called with the Arm32Store build lock held."""
import hashlib
import os
from pathlib import Path
import re
import shutil
import struct
import sys
import tempfile

import pack_android as pack
import pack_arm32
import pack_dump
import arm32_romfs

TOOLS = pack.SPLIT.parent
BUILDER = TOOLS / 'vk_android_build.py'
TABLES = ('shader_map.tsv', 'shader_facts.tsv', 'shader_pairs.tsv', 'pso_pairs.tsv')
# Arm32Shaders.java: code token, active shader slot, library length, inputs,
# cached RomFS length and modification time in milliseconds (zero for a folder).
RECORD = struct.Struct('<32sBQ12sQQ')


def source_stamp(image):
    if image.parent.is_symlink() or image.is_symlink():
        raise ValueError('invalid ARM32 RomFS path')
    try:
        st = image.stat()
    except FileNotFoundError:
        return 0, 0
    return st.st_size, st.st_mtime_ns // 1000000


def source_main(dump, code, pin):
    title, version, encoder, _ = pack_arm32.PIN.unpack(pin)
    prefix, _, modules = pack_arm32.sources(dump, version, encoder)
    with (code / 'arm32.pack').open('rb') as f:
        if f.read(len(prefix)) != prefix:
            raise ValueError('shader source does not match verified ARM32 code')
    scanned, versions, _ = pack_dump.scan(dump)
    if title != scanned:
        raise ValueError('wrong title for ARM32 shaders')
    main = pack_dump.version_part(dump, versions, version, 'exefs') / 'main'
    print(f'ARM32 shaders: {title:016X} update {version} main build {modules[0][0][1].hex()}', flush=True)
    return main, pack_dump.version_part(dump, versions, version, 'romfs')


def build(work, main, root, game, chain, vk, abi, logdir):
    profile = work / game
    profile.mkdir()
    (profile / 'game.tsv').write_text(f'title_id\t{game}\nshader_note\tARM32 full scan\n', encoding='utf-8')
    pkg, output = work / 'pkg', work / 'out'
    env = dict(DM_GAME=str(profile), J='1', DM_SPLIT_SELECTED='0', DM_SPLIT_TARGETED='0',
               DM_SPLIT_RESUME='', DM_SPLIT_WORKER='', PN_REUSE='0', DM_SPLIT_DIFF_DIR='',
               DM_NVN_SHDUMP_DIR=str(work / 'no-dumps'), DM_SPLIT_FILES='',
               WORK=str(work), TMPDIR=str(work), NX_PACK_WORK=str(work),
               XLATE='libdmsh_xlate.so', SPIRV_VAL='libSPIRV-Tools-shared.so',
               DMSH_VK_XLATE_J='2', DMSH_VK_ZSTD_LEVEL='3', DMSH_VK_PROCS='1',
               DMSH_VK_WORKERS='1', DMSH_VK_REQUIRE_ALL='1', DMSH_VK_ABSENT_FILE='',
               DMSH_VK_DELTA_FROM='', DMSH_VK_RESULTS=str(work / 'results'))

    def run(stage, tool, args):
        print(f'ARM32 shaders: {stage}', flush=True)
        log = logdir / (stage + '.log')
        if pack.run_in_process(tool, args, env, log):
            raise ValueError(f'ARM32 shader {stage} failed. See {log.name}')
        if stage == 'split':
            with log.open(errors='replace') as lines:
                if any(line.startswith('unreadable:') for line in lines):
                    raise ValueError('incomplete ARM32 shader scan')

    run('split', pack.SPLIT, [root, main, pkg, *(profile / name for name in TABLES)])
    keys = pack.map_keys(profile / TABLES[0])
    if not keys:
        raise ValueError('no shaders found in ARM32 main or RomFS')
    print(f'ARM32 shaders: {len(keys)} distinct stage keys', flush=True)
    env['J'] = '2'
    run('translate', BUILDER, ['--target', 'vulkan', pkg, output])
    folder = output / ('v-' + vk)
    lib = folder / 'dmsh_vk.lib'
    inputs = pack.dmsh_chain.inputs(pack.game.load(profile))
    with (folder / 'inputs.tsv').open(encoding='utf-8') as f:
        stamp = dict(line.rstrip('\n').split('\t', 1) for line in f if line.strip() and not line.startswith('#'))
    if stamp != {'game': game, 'inputs': inputs}:
        raise ValueError('ARM32 shader stamp mismatch')
    with lib.open('rb') as f:
        h = f.read(128)
    if (len(h) != 128 or struct.unpack_from('<II', h) != (0x4b56534d, 1)
            or h[8:72] != struct.pack('<16s16s16s16s', *(x.encode() for x in (chain, vk, game, inputs)))
            or h[116:] != abi.encode() or struct.unpack_from('<I', h, 72)[0] != len(keys)
            or not struct.unpack_from('<I', h, 88)[0]):
        raise ValueError('invalid or incomplete ARM32 shader library')
    run('validate', BUILDER, ['--check', lib])
    return folder, inputs


def prepare(dump, code, chain, vk, abi):
    base = code.parent
    if code.name not in ('code0', 'code1') or any(not re.fullmatch('[0-9a-f]{12}', x) for x in (chain, vk, abi)):
        raise ValueError('invalid ARM32 shader selection')
    current = (base / 'current').read_bytes()
    if len(current) != 77 or code.name != f'code{current[76]}':
        raise ValueError('ARM32 selection changed')
    pin = current[:76]
    title, version, _, _ = pack_arm32.PIN.unpack(pin)
    if base.name != f'{title:016X}-{version:08X}':
        raise ValueError('invalid ARM32 build directory')
    main, tree = source_main(dump, code, pin)
    image = base / 'romfs' / 'arm32.romfs'
    stamp = source_stamp(image)
    dest = base / 'shaders' / ('v-' + vk)
    for path in (dest.parent, dest):
        path.mkdir(exist_ok=True)
        if path.is_symlink():
            raise ValueError('invalid ARM32 shader directory')
    marker = dest / 'current'
    if marker.is_symlink():
        raise ValueError('invalid ARM32 shader record')
    slot = 0
    if marker.exists():
        old = marker.read_bytes()
        if len(old) == RECORD.size and old[32] in (0, 1):
            slot = 1 - old[32]
    with tempfile.TemporaryDirectory(dir=dest, prefix='.build-') as tmp:
        work = Path(tmp)
        def scan(root):
            return build(work, main, root, f'{title:016X}', chain, vk, abi, dest)
        if stamp != (0, 0):
            with arm32_romfs.mounted(image, pin) as root:
                folder, inputs = scan(root)
        elif tree.is_dir() and any(tree.iterdir()):
            folder, inputs = scan(tree)
        else:
            raise ValueError('no populated RomFS for ARM32 shaders')
        if current != (base / 'current').read_bytes() or stamp != source_stamp(image):
            raise ValueError('ARM32 sources changed during preparation')
        source_main(dump, code, pin)
        size = (folder / 'dmsh_vk.lib').stat().st_size
        ready = work / 'ready'
        ready.mkdir()
        for name in ('dmsh_vk.lib', 'inputs.tsv'):
            os.replace(folder / name, ready / name)
        record = RECORD.pack(hashlib.sha256(pin).digest(), slot, size, inputs.encode(), *stamp)
        with (work / 'pending').open('xb') as f:
            f.write(record)
            f.flush()
            os.fsync(f.fileno())
        # Replace only the inactive slot. A failed build leaves the active library intact.
        target = dest / str(slot)
        if target.exists():
            shutil.rmtree(target)
        os.replace(ready, target)
        os.replace(work / 'pending', marker)
        print(f'ARM32 shaders: verified and published {size} bytes', flush=True)


if __name__ == '__main__':
    prepare(Path(sys.argv[1]), Path(sys.argv[2]), *sys.argv[3:])
