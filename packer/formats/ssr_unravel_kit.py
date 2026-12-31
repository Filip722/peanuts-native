# Unravel Two's KIT index and numbered payload parts. The Phyre reader already
# understands the effects inside them. Only those members need decoding in full.
from itertools import groupby
import re
import struct

MAGICS = ((0, b'kit!'),)
JOB = None
BLOCK = 65536
HEADER = struct.Struct('<4sIIIQII')
PART = re.compile(r"(.+\.kit)\.([0-9]+)$", re.IGNORECASE)
ENTRY = struct.Struct('<I4xHI2xQQ24x')  # name hash, part, offset, stored size, decoded size


def contents(f, stored, raw):
    """Yield the blocks of an entry, retaining the LZ4 dictionary across blocks."""
    if stored == raw:
        data = f.read(min(raw, 4))
        yield data
        rest = f.read(raw - len(data))
        if len(data) + len(rest) != raw: raise ValueError('truncated uncompressed KIT member')
        yield rest
        return
    previous = b''
    while stored:
        if stored < 4: raise ValueError('truncated KIT block length')
        (size,) = struct.unpack('<I', f.read(4))
        stored -= 4
        if not 0 < size <= stored or not raw: raise ValueError('invalid KIT block length')
        dst = min(raw, BLOCK)
        chunk = f.read(size)
        from lz4.block import decompress
        previous = decompress(chunk, uncompressed_size=dst, dict=previous) if previous else decompress(chunk, uncompressed_size=dst)
        if len(previous) != dst: raise ValueError('short KIT block')
        stored -= size
        raw -= dst
        yield previous
    if raw: raise ValueError('truncated KIT member')


def layout(index):
    header = index.read(HEADER.size)
    if len(header) != HEADER.size: return None
    magic, v1, v2, v3, info, count, parts = HEADER.unpack(header)
    if magic != b'kit!' or (v1, v2, v3) != (1, 1, 1): return None
    # One byte precedes the directory. The final four bytes close the index.
    start = HEADER.size + info + 1
    if start + count * ENTRY.size != index.seek(-4, 2) or index.read(4) != b'!tik': return None
    return start, count, parts


def takes(ss, path, rel, head, args):
    return head.startswith(b'kit!') or bool(PART.fullmatch(rel))


def scan(ss, path, rel, head, args, found, trees):
    if not head.startswith(b'kit!'):
        # These are byte ranges addressed by the index, not independent containers.
        # Literal bytes inside LZ4 blocks look like incomplete (or wrongly paired) NVN shaders.
        base, _, suffix = path.rpartition('.')
        if not ss.os.path.exists(base): return None
        with ss.open(base, 'rb') as index:
            shape = layout(index)
        return (rel, {}, set(), trees) if shape and int(suffix) < shape[2] else None
    with ss.open(path, 'rb') as index:
        shape = layout(index)
        if not shape: return None
        start, count, parts = shape
        index.seek(start)
        records = ENTRY.iter_unpack(index.read(count * ENTRY.size))
        entries = sorted((part, off, name, stored, raw) for name, part, off, stored, raw in records)
    for part, group in groupby(entries, key=lambda e: e[0]):
        if part >= parts: raise ValueError(f'{rel}: KIT member names absent part {part}')
        with ss.open(f'{path}.{part}', 'rb') as f:
            end = f.seek(0, 2)
            for _, off, name, stored, raw in group:
                if not raw: continue
                if not stored or off + stored > end: raise ValueError(f'{rel}.{part}: invalid member at {off:#x}')
                f.seek(off)
                blocks = contents(f, stored, raw)
                first = next(blocks)
                if first.startswith(b'RYHP'):
                    found += ss.phyre_shaders(first + b''.join(blocks), f'/{rel}#KIT@{name:08x}')
    return rel, ss.uniq_keys(found), ss.var_pairs(found), trees
