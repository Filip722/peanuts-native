"""Synthetic ARM32 shader preparation and cache publication. No device files."""
import hashlib
from pathlib import Path
import struct
import sys
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_pack_arm32 as fixture
import prepare_arm32_shaders as shader
from arm32_romfs import DIR, FILE, END, HEADER, PREFIX, mounted
import romfs

GAME = '0100000000010000'
VERSIONS = ('1'*12, '2'*12, '3'*12)


def archive():
    # Synthetic BNSH with one vertex stage and a short control section.
    data = bytearray(0xc00)
    data[:4] = b'BNSH'
    data[0x60:0x64] = b'grsc'
    struct.pack_into('<I', data, 0x1c, len(data))
    struct.pack_into('<IQ', data, 0x7c, 1, 0x100)
    struct.pack_into('<Q', data, 0x110, 0x140)
    struct.pack_into('<Q', data, 0x148, 0x1a0)
    struct.pack_into('<QQII', data, 0x1a8, 0x200, 0xb00, 0x100, 0x850)
    struct.pack_into('<I', data, 0x200, 0x98761234)
    struct.pack_into('<I', data, 0x220, 0x850)
    struct.pack_into('<I', data, 0x904, 0x100)
    struct.pack_into('<I', data, 0xb00, 0x12345678)
    struct.pack_into('<I', data, 0xb30, 0x461)
    return data


def image(pin, content):
    dirs = DIR.pack(0, END, 24, END, END, 0) + DIR.pack(0, END, END, 0, END, 3) + b'sub\0'
    files = FILE.pack(24, END, 0, len(content), END, 4) + b'test'
    body = HEADER.pack(80, 0, 0, 80, len(dirs), 0, 0, 80+len(dirs), len(files), 256)
    body = (body + dirs + files).ljust(256, b'\0') + content + b'trailer'
    return PREFIX.pack(b'PNROMFS1', pin, 0, len(body)) + body


class ShaderPreparation(fixture.Fixture):
    def setUp(self):
        super().setUp()
        # Uncompressed synthetic NSO so the real split also runs without host lz4.
        main = fixture.module(0)
        struct.pack_into('<I', main, 12, 0)
        main[256:296] = main[258:298]
        (self.exe / 'main').write_bytes(main)
        (self.dump / 'base/romfs/file').unlink()
        self.base = self.out / (GAME + '-00000000')
        self.code = self.base / 'code0'
        self.code.mkdir(parents=True)
        self.image = self.base / 'romfs/arm32.romfs'
        self.image.parent.mkdir()
        prefix = shader.pack_arm32.sources(self.dump, 0, bytes(32))[0]
        (self.code / 'arm32.pack').write_bytes(prefix)
        self.pin = shader.pack_arm32.PIN.pack(int(GAME, 16), 0, bytes(32), hashlib.sha256(prefix).digest())
        (self.base / 'current').write_bytes(self.pin + b'\0')
        self.image.write_bytes(image(self.pin, archive()))
        self.dest = self.base / 'shaders' / ('v-' + VERSIONS[1])

    def test_view(self):
        with mounted(self.image, self.pin) as root:
            self.assertEqual(list(romfs.os.walk(root)), [(root, ['sub'], []), (root+'/sub', [], ['test'])])
            path = root + '/sub/test'
            with romfs.open(path, 'rb') as f:
                self.assertEqual(f.read(), archive())
                f.seek(-2, 2)
                self.assertEqual(len(f.read(50)), 2)
                if sys.version_info >= (3, 12):
                    with romfs.mmap.whole(f) as mm:
                        self.assertEqual(mm[:], archive())
                    with self.assertRaises(ValueError):
                        romfs.mmap.mmap(f.fileno(), len(archive()) + 1)
            with self.assertRaises(OSError):
                romfs.open(path, 'wb')
        self.assertFalse(romfs.os.path.isdir(root))

    def test_bad_input(self):
        original = self.image.read_bytes()
        for offset, replacement in [(0, b'X'), (8, b'X'), (88, bytes(8)), (96+24, b'\xff'*8),
                                    (176+24+4, struct.pack('<I', 24)), (176+48, b'../'),
                                    (176+52+16, b'\xff'*8)]:
            data = bytearray(original)
            data[offset:offset+len(replacement)] = replacement
            self.image.write_bytes(data)
            with self.subTest(offset=offset), self.assertRaises(ValueError), mounted(self.image, self.pin):
                self.fail('accepted invalid image')

    def test_file_beyond_four_gib(self):
        # The actual image exceeds 4 GiB. Use a sparse fixture and keep
        # directory tables after the data as in a standard Switch RomFS.
        offset = (1 << 32) + 128
        dirs = DIR.pack(0, END, END, 0, END, 0)
        files = FILE.pack(0, END, offset, 4, END, 4) + b'test'
        pos = 256 + offset + 4
        with self.image.open('wb') as f:
            f.write(PREFIX.pack(b'PNROMFS1', self.pin, 0, pos + len(dirs + files)))
            f.write(HEADER.pack(80, 0, 0, pos, len(dirs), 0, 0, pos + len(dirs), len(files), 256))
            f.seek(PREFIX.size + pos - 4)
            f.write(b'DATA' + dirs + files)
        with mounted(self.image, self.pin) as root:
            self.assertEqual((romfs.Path(root) / 'test').read_bytes(), b'DATA')

    def test_split_and_publish(self):
        # Run PN's splitter. Stub only the Android translator and its validator.
        actual = shader.pack.run_in_process
        def tool(script, args, env, log):
            if script == shader.pack.SPLIT:
                rc = actual(script, args, env, log)
                self.assertEqual(rc, 0, log.read_text()[-1100:])
                return rc
            if args[0] == '--check':
                return self.invalid
            profile = shader.pack.game.load(env['DM_GAME'])
            data = archive()
            key = hashlib.sha256(data[0x200:0xa50] + data[0xb00:]).hexdigest()[:16]
            self.assertEqual(shader.pack.map_keys(profile.table('shader_map.tsv')), {key})
            self.assertEqual(env['DMSH_VK_REQUIRE_ALL'], '1')
            out = args[3] / ('v-' + VERSIONS[1])
            out.mkdir(parents=True)
            inputs = shader.pack.dmsh_chain.inputs(profile)
            shader.pack.dmsh_chain.write_stamp(out, profile.id, inputs)
            h = bytearray(160)
            struct.pack_into('<II16s16s16s16sI', h, 0, 0x4b56534d, 1, VERSIONS[0].encode(),
                             VERSIONS[1].encode(), profile.id.encode(), inputs.encode(), 1)
            struct.pack_into('<I', h, 88, 1)
            h[116:128] = VERSIONS[2].encode()
            (out / 'dmsh_vk.lib').write_bytes(h)
            return 0

        with mock.patch.object(shader.pack, 'run_in_process', side_effect=tool):
            self.invalid = False
            shader.prepare(self.dump, self.code, *VERSIONS)
            marker = self.dest / 'current'
            old = marker.read_bytes()
            self.assertEqual(old[:33], hashlib.sha256(self.pin).digest() + b'\0')
            self.invalid = True
            with self.assertRaisesRegex(ValueError, 'validate'):
                shader.prepare(self.dump, self.code, *VERSIONS)
            self.assertEqual(marker.read_bytes(), old)
            self.assertTrue((self.dest / '0/dmsh_vk.lib').is_file())
            self.invalid = False
            shader.prepare(self.dump, self.code, *VERSIONS)
            self.assertEqual(marker.read_bytes()[32], 1)
            self.assertEqual(list(self.code.iterdir()), [self.code / 'arm32.pack'])

    def test_changed_code_and_missing_romfs(self):
        self.image.unlink()
        with self.assertRaisesRegex(ValueError, 'no populated'):
            shader.prepare(self.dump, self.code, *VERSIONS)
        (self.exe / 'main').write_bytes(fixture.module(0))
        with self.assertRaisesRegex(ValueError, 'does not match'):
            shader.prepare(self.dump, self.code, *VERSIONS)


if __name__ == '__main__':
    unittest.main()
