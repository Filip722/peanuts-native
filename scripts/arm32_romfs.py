"""Bounded view of the private PNROMFS1 payload for an in-process shader split."""
import contextlib
import os
import stat
import struct

import nup
import romfs

PREFIX = struct.Struct('<8s76sIQ')
HEADER = struct.Struct('<10Q')
DIR = struct.Struct('<6I')
FILE = struct.Struct('<IIQQII')
END = 0xffffffff


class Arm32Image(romfs.Image):
    # Reuse Image's binary search, walk and bounded pread/mmap. Only metadata
    # is held here. File offsets refer to the descriptor checked at mount time.
    def __init__(self, path, fd, pin):
        self.path, self.fd, self.stat = str(path), fd, os.fstat(fd)
        size = self.stat.st_size

        def read(offset, length):
            if offset > size or length > size - offset:
                raise ValueError('ARM32 RomFS range outside image')
            block = nup.pread(fd, length, offset)
            if len(block) != length:
                raise ValueError('short ARM32 RomFS read')
            return block

        if not stat.S_ISREG(self.stat.st_mode):
            raise ValueError('invalid ARM32 RomFS file')
        magic, identity, reserved, length = PREFIX.unpack(read(0, PREFIX.size))
        if (magic != b'PNROMFS1' or identity != pin or reserved or length != size - PREFIX.size):
            raise ValueError('ARM32 RomFS does not match the active code')
        head = HEADER.unpack(read(PREFIX.size, HEADER.size))
        data = head[9]
        if head[0] != HEADER.size or not HEADER.size <= data <= length:
            raise ValueError('invalid ARM32 RomFS header')
        end = length
        ranges = []
        for start, count in zip(head[1:9:2], head[2:9:2]):
            if not count:
                continue
            if start < HEADER.size or start + count > length or start <= data < start + count:
                raise ValueError('invalid ARM32 RomFS table')
            if any(start < b and start + count > a for a, b in ranges):
                raise ValueError('overlapping ARM32 RomFS tables')
            ranges.append((start, start + count))
            if start > data:
                end = min(end, start)
        if head[4] + head[8] > 128 << 20:
            raise ValueError('ARM32 RomFS metadata too large')
        dirs = read(PREFIX.size + head[3], head[4])
        files = read(PREFIX.size + head[7], head[8])
        visited = set()

        def record(fmt, table, pos, parent):
            key = (fmt, pos)
            if (pos % 4 or pos + fmt.size > len(table) or key in visited or len(visited) >= 500000):
                raise ValueError('invalid or repeated ARM32 RomFS entry')
            visited.add(key)
            owner, sibling, first, second, _, n = fmt.unpack_from(table, pos)
            start = pos + fmt.size
            if (parent is not None and owner != parent) or n > 0x300 or start + n > len(table):
                raise ValueError('invalid ARM32 RomFS directory link or name length')
            name = table[start:start+n]
            if (parent is None) != (not n) or b'/' in name or b'\0' in name or name in (b'.', b'..'):
                raise ValueError('invalid ARM32 RomFS name')
            return name, sibling, first, second

        self.nodes = [(b'', None)]
        _, _, child, file = record(DIR, dirs, 0, None)
        pending = [(0, 0, child, file, 0)]
        for index, parent, child, file, depth in pending:
            if depth > 64:
                raise ValueError('ARM32 RomFS tree too deep')
            children = {}
            while child != END:
                pos = child
                name, child, sub, item = record(DIR, dirs, pos, parent)
                if name in children:
                    raise ValueError('duplicate ARM32 RomFS directory')
                children[name] = (pos, sub, item)
            while file != END:
                name, file, offset, count = record(FILE, files, file, parent)
                if name in children or data + offset + count > end:
                    raise ValueError('duplicate or out-of-range ARM32 RomFS file')
                children[name] = (PREFIX.size + data + offset, count)
            self.nodes[index] = (self.name(index), (len(self.nodes), len(children), 0, 0, 0, 0))
            for name, item in sorted(children.items()):
                if len(item) == 3:
                    pending.append((len(self.nodes), *item, depth + 1))
                    self.nodes.append((name, None))
                else:
                    self.nodes.append((name, (*item, 0, 0, 1, 0)))
        if len(pending) == len(self.nodes):
            raise ValueError('empty ARM32 RomFS')
        print(f'ARM32 RomFS: {len(self.nodes) - len(pending)} files available', flush=True)

    def name(self, k): return self.nodes[k][0]
    def entry(self, k): return self.nodes[k][1]
    def open_raw(self, k): return romfs._File(self, k, source_fd=self.fd)


@contextlib.contextmanager
def mounted(path, pin):
    if path.parent.is_symlink():
        raise ValueError('invalid ARM32 RomFS directory')
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    try:
        with romfs.mount(Arm32Image(path, fd, pin)) as root:
            yield root
    finally:
        os.close(fd)
