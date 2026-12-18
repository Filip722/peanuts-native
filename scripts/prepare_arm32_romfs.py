"""Private ARM32 RomFS image: the game's RomFS (the selected version's, as the shader step reads it) written as a standard Switch RomFS image
behind the 96-byte PNROMFS1 prefix that binds it to the selected code (engine/host/arm32/runtime.c open_romfs, scripts/arm32_romfs.py).
The ARM32 host serves it to the game as the current program's storage (filesystem command 200). Called with the Arm32Store build lock held.

Usage: prepare_arm32_romfs.py <game files: .nup, dump folder or direct NSP folder> <the build's code0 or code1 folder>
"""
import os
from pathlib import Path
import shutil
import struct
import sys

import pack_arm32
import pack_dump
import romfs
from arm32_romfs import DIR, END, FILE, HEADER, PREFIX, mounted

DATA = 0x200        # where the file data starts in the image, as a standard RomFS (the tables follow the data)
ALIGN = 0x10        # each file's data starts on 16 bytes
SPARE = 512 << 20   # free space left beside the image
PENDING = '.arm32.romfs.pending'


def name_hash(parent, name):
    h = parent ^ 123456789
    for c in name:
        h = (((h >> 5) | (h << 27)) & 0xffffffff) ^ c
    return h


def buckets(count):
    if count < 3:
        return 3
    if count < 19:
        return count | 1
    while any(count % p == 0 for p in (2, 3, 5, 7, 11, 13, 17)):
        count += 1
    return count


def align(n, a): return (n + a - 1) // a * a


def tree(root):
    """The RomFS as nested dicts: name (bytes), dirs, files [(name, path, size)], each sorted by name"""
    def visit(path, name, depth):
        if depth > 64:
            raise ValueError('RomFS tree too deep')
        node = {'name': name, 'dirs': [], 'files': []}
        with romfs.scandir(path) as entries:
            kids = sorted(((os.fsencode(e.name), e) for e in entries), key=lambda x: x[0])
        for n, e in kids:
            if not n or len(n) > 0x300:
                raise ValueError('invalid RomFS name')
            if e.is_dir():
                node['dirs'].append(visit(e.path, n, depth + 1))
            else:
                node['files'].append((n, e.path, e.stat().st_size))
        return node
    return visit(str(root), b'', 0)


def layout(top):
    """The image's tables for the tree: (header, tables, files [(path, offset in the image, size)], image length)"""
    dirs = []                       # [node, parent index] in table order (depth first)
    def order(node, parent):
        dirs.append([node, parent])
        here = len(dirs) - 1
        for d in node['dirs']:
            order(d, here)
    order(top, 0)
    doff, pos = [], 0
    for node, _ in dirs:
        doff.append(pos)
        pos += DIR.size + align(len(node['name']), 4)
    index = {id(node): i for i, (node, _) in enumerate(dirs)}
    files, foff, data, pos = [], [], [], 0   # files: [(dir index, name, path, size)]
    for i, (node, _) in enumerate(dirs):
        for name, path, size in node['files']:
            files.append((i, name, path, size))
            foff.append(pos)
            pos += FILE.size + align(len(name), 4)
    end = 0
    for _, _, _, size in files:
        data.append(end)
        end = align(end + size, ALIGN)
    first_file = {}
    for k, (i, _, _, _) in enumerate(files):
        first_file.setdefault(i, k)

    dir_table, file_table = bytearray(), bytearray()
    dir_hash = [END] * buckets(len(dirs))
    file_hash = [END] * buckets(len(files))
    for i, (node, parent) in enumerate(dirs):
        parent_off = doff[parent]
        siblings = dirs[parent][0]['dirs']
        sibling = END
        if i:
            at = next(j for j, d in enumerate(siblings) if d is node)
            if at + 1 < len(siblings):
                sibling = doff[index[id(siblings[at + 1])]]
        child = doff[index[id(node['dirs'][0])]] if node['dirs'] else END
        file = foff[first_file[i]] if i in first_file else END
        b = name_hash(parent_off, node['name']) % len(dir_hash)
        dir_table += DIR.pack(parent_off, sibling, child, file, dir_hash[b], len(node['name']))
        dir_table += node['name'].ljust(align(len(node['name']), 4), b'\0')
        dir_hash[b] = doff[i]
    for k, (i, name, _, size) in enumerate(files):
        sibling = foff[k + 1] if k + 1 < len(files) and files[k + 1][0] == i else END
        b = name_hash(doff[i], name) % len(file_hash)
        file_table += FILE.pack(doff[i], sibling, data[k], size, file_hash[b], len(name))
        file_table += name.ljust(align(len(name), 4), b'\0')
        file_hash[b] = foff[k]

    at = align(DATA + end, 4)
    parts = [struct.pack(f'<{len(dir_hash)}I', *dir_hash), bytes(dir_table),
             struct.pack(f'<{len(file_hash)}I', *file_hash), bytes(file_table)]
    offsets = []
    for p in parts:
        offsets.append(at)
        at += len(p)
    header = HEADER.pack(HEADER.size, offsets[0], len(parts[0]), offsets[1], len(parts[1]),
                         offsets[2], len(parts[2]), offsets[3], len(parts[3]), DATA)
    return header, b''.join(parts), [(path, DATA + data[k], size) for k, (_, _, path, size) in enumerate(files)], at


def ready(image, pin):
    """Whether the image there is this code's: its prefix names the pin and its length is the file's"""
    try:
        with open(image, 'rb') as f:
            magic, identity, reserved, length = PREFIX.unpack(f.read(PREFIX.size))
        return magic == b'PNROMFS1' and identity == pin and not reserved and length == image.stat().st_size - PREFIX.size
    except (OSError, struct.error):
        return False


def write(root, image, pin):
    header, tables, files, length = layout(tree(root))
    if not files:
        raise ValueError('the game has no RomFS files')
    pending = image.parent / PENDING
    pending.unlink(missing_ok=True)
    free = shutil.disk_usage(image.parent).free
    if free < PREFIX.size + length + SPARE:
        raise ValueError(f'not enough free space for the ARM32 RomFS: it needs {(PREFIX.size + length + SPARE) / 1e9:.1f} GB, '
                         f'{free / 1e9:.1f} GB is free')
    print(f'ARM32 RomFS: {len(files)} files, {length / 1e9:.2f} GB', flush=True)
    step, done, shown = 1 << 30, 0, 0
    try:
        with open(pending, 'xb') as out:
            out.write(PREFIX.pack(b'PNROMFS1', pin, 0, length) + header)
            for path, offset, size in files:
                out.seek(PREFIX.size + offset)
                copied = 0
                with romfs.open(path, 'rb') as f:
                    while copied < size:
                        block = f.read(min(8 << 20, size - copied))
                        if not block:
                            break
                        out.write(block)
                        copied += len(block)
                if copied != size:
                    raise ValueError(f'short RomFS file: {path}')
                done += size
                if done - shown >= step:
                    shown = done
                    print(f'ARM32 RomFS: {done / 1e9:.1f} GB written', flush=True)
            out.seek(PREFIX.size + length - len(tables))
            out.write(tables)
            out.truncate(PREFIX.size + length)
            out.flush()
            os.fsync(out.fileno())
        with mounted(pending, pin):   # reads it back as the shader step and the host do
            pass
        os.replace(pending, image)
    except BaseException:
        pending.unlink(missing_ok=True)
        raise
    print(f'ARM32 RomFS: written {image}', flush=True)


def prepare(dump, code):
    base = code.parent
    if code.name not in ('code0', 'code1'):
        raise ValueError('invalid ARM32 code folder')
    current = (base / 'current').read_bytes()
    if len(current) != 77 or code.name != f'code{current[76]}':
        raise ValueError('ARM32 selection changed')
    pin = current[:76]
    title, version, encoder, _ = pack_arm32.PIN.unpack(pin)
    if base.name != f'{title:016X}-{version:08X}':
        raise ValueError('invalid ARM32 build directory')
    prefix = pack_arm32.sources(dump, version, encoder)[0]
    with (code / 'arm32.pack').open('rb') as f:
        if f.read(len(prefix)) != prefix:
            raise ValueError('the game files do not match the verified ARM32 code')
    scanned, versions, _ = pack_dump.scan(dump)
    if title != scanned:
        raise ValueError('wrong title for the ARM32 RomFS')
    folder = base / 'romfs'
    if folder.is_symlink():
        raise ValueError('invalid ARM32 RomFS directory')
    folder.mkdir(mode=0o700, exist_ok=True)
    image = folder / 'arm32.romfs'
    if image.is_symlink():
        raise ValueError('invalid ARM32 RomFS path')
    if ready(image, pin):
        print('ARM32 RomFS: the image for this code is already there', flush=True)
        return
    root = pack_dump.version_part(dump, versions, version, 'romfs')
    print(f'ARM32 RomFS: {title:016X} update {version} from {root}', flush=True)
    write(root, image, pin)


if __name__ == '__main__':
    prepare(Path(sys.argv[1]), Path(sys.argv[2]))
