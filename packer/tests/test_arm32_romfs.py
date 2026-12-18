"""The ARM32 RomFS step (scripts/prepare_arm32_romfs.py) on a synthetic game. No device files."""
import hashlib
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_pack_arm32 as fixture
import prepare_arm32_romfs as step
from arm32_romfs import DIR, END, FILE, HEADER, PREFIX, mounted
import romfs

GAME = '0100000000010000'


class RomfsStep(fixture.Fixture):
    def setUp(self):
        super().setUp()
        tree = self.dump / 'base/romfs'
        (tree / 'file').write_bytes(b'fixture')
        (tree / 'Data/Sub').mkdir(parents=True)
        (tree / 'Data/a.bin').write_bytes(bytes(range(256)) * 3)
        (tree / 'Data/Sub/z').write_bytes(b'z' * 17)
        (tree / 'Data/Sub/empty').write_bytes(b'')
        (tree / 'Empty').mkdir()
        self.base = self.out / (GAME + '-00000000')
        self.code = self.base / 'code0'
        self.code.mkdir(parents=True)
        prefix = step.pack_arm32.sources(self.dump, 0, bytes(32))[0]
        (self.code / 'arm32.pack').write_bytes(prefix)
        self.pin = step.pack_arm32.PIN.pack(int(GAME, 16), 0, bytes(32), hashlib.sha256(prefix).digest())
        (self.base / 'current').write_bytes(self.pin + b'\0')
        self.image = self.base / 'romfs/arm32.romfs'

    def test_written_image_reads_back(self):
        step.prepare(self.dump, self.code)
        data = self.image.read_bytes()
        magic, pin, reserved, length = PREFIX.unpack_from(data)
        self.assertEqual((magic, pin, reserved, length), (b'PNROMFS1', self.pin, 0, len(data) - PREFIX.size))
        head = HEADER.unpack_from(data, PREFIX.size)
        self.assertEqual((head[0], head[9]), (80, step.DATA))   # the host checks the 80-byte header size
        with mounted(self.image, self.pin) as root:
            walked = [(Path(d).relative_to(root).as_posix(), ds, sorted(fs)) for d, ds, fs in romfs.os.walk(root)]
            self.assertEqual(walked, [('.', ['Data', 'Empty'], ['file']), ('Data', ['Sub'], ['a.bin']),
                                      ('Data/Sub', [], ['empty', 'z']), ('Empty', [], [])])
            for rel in ('file', 'Data/a.bin', 'Data/Sub/z', 'Data/Sub/empty'):
                self.assertEqual((romfs.Path(root) / rel).read_bytes(), (self.dump / 'base/romfs' / rel).read_bytes(), rel)

    def test_hash_chains_find_every_entry(self):
        # A game finds a path through the hash tables, not the sibling links: every entry is in its bucket's chain
        step.prepare(self.dump, self.code)
        data = memoryview(self.image.read_bytes())[PREFIX.size:]
        head = HEADER.unpack_from(data)
        for (hoff, hsize, moff, msize), fmt in (((head[1], head[2], head[3], head[4]), DIR),
                                                ((head[5], head[6], head[7], head[8]), FILE)):
            table = bytes(data[moff:moff + msize])
            n = hsize // 4
            heads = struct.unpack_from(f'<{n}I', data, hoff)
            pos = 0
            while pos < len(table):
                parent, *_, name_len = fmt.unpack_from(table, pos)
                name = table[pos + fmt.size:pos + fmt.size + name_len]
                chain, at = set(), heads[step.name_hash(parent, name) % n]
                while at != END:
                    chain.add(at)
                    at = fmt.unpack_from(table, at)[4]
                self.assertIn(pos, chain, name)
                pos += fmt.size + step.align(name_len, 4)

    def test_known_hash(self):
        # Atmosphere's and yuzu's RomFS hash: the root's key and one name
        self.assertEqual(step.name_hash(0, b''), 123456789)
        h = 123456789
        for c in b'Data':
            h = (((h >> 5) | (h << 27)) & 0xffffffff) ^ c
        self.assertEqual(step.name_hash(0, b'Data'), h)
        self.assertEqual([step.buckets(n) for n in (0, 2, 4, 18, 19, 20)], [3, 3, 5, 19, 19, 23])

    def test_kept_when_it_matches_and_rewritten_when_it_does_not(self):
        step.prepare(self.dump, self.code)
        stamp = self.image.stat().st_mtime_ns
        step.prepare(self.dump, self.code)
        self.assertEqual(self.image.stat().st_mtime_ns, stamp)
        other = bytearray(self.image.read_bytes())
        other[60] ^= 1   # another code's pin
        self.image.write_bytes(other)
        step.prepare(self.dump, self.code)
        self.assertTrue(step.ready(self.image, self.pin))
        self.assertFalse((self.image.parent / step.PENDING).exists())

    def test_refuses_another_selection(self):
        (self.base / 'current').write_bytes(self.pin + b'\1')
        with self.assertRaises(ValueError):
            step.prepare(self.dump, self.code)
        self.assertFalse(self.image.exists())


if __name__ == '__main__':
    unittest.main()
