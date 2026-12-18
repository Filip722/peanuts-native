"""Isolated Android ARM32 code cache. Synthetic inputs only."""
import contextlib
import hashlib
import hashlib
import io
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'scripts'))
import pack_android
import pack_arm32 as cache


def module(provider):
    # Same two-module ABS32 and RELATIVE example as engine/host/arm32/tests/test_nso.c.
    text, ro, data = 256, 298, 394
    f = bytearray(data + 96)

    def put(offset, *words):
        struct.pack_into('<' + 'I' * len(words), f, offset, *words)

    f[:4] = b'NSO0'
    put(12, 1)
    put(16, text, 0, 40, 0, ro, 4096, 96, 0, data, 8192, 96, 32)
    f[64:80] = bytes([1 + provider]) * 16
    put(0x60, 42, 96, 96)
    put(0x90, 48, 6, 16, 32)
    f[text:text+2] = bytes([240, 25])
    put(text + 6, 8)
    f[text+10:text+14] = b'MOD0'
    put(text + 14, 8192, 8192 + 88, 8192 + 120)
    put(ro, 1, 2, 1)
    put(ro + 32, 1, 8192 if provider else 0)
    f[ro + 44] = 16
    f[ro + 46] = provider
    f[ro+48:ro+54] = b'\0flag\0'
    put(ro + 56, 8192, 0x102, 8192 + 124, 23)
    put(data, 4)
    put(data + 8, 4, 4096, 5, 4144, 6, 4112, 10, 6, 11, 16, 17, 4152, 18, 16, 19, 8, 0, 0)
    return f


class Fixture(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dump = Path(tmp.name) / 'dump'
        self.exe = self.dump / 'base/exefs'
        self.exe.mkdir(parents=True)
        (self.dump / 'base/romfs').mkdir()
        (self.dump / 'base/romfs/file').write_bytes(b'fixture')
        self.meta = bytearray(160)
        self.meta[:4] = b'META'
        self.meta[12] = 4
        struct.pack_into('<II', self.meta, 112, 128, 32)
        self.meta[128:132] = b'ACI0'
        struct.pack_into('<Q', self.meta, 144, 0x0100000000010000)
        (self.exe / 'main.npdm').write_bytes(self.meta)
        (self.exe / 'main').write_bytes(module(0))
        (self.exe / 'sdk').write_bytes(module(1))
        self.out = Path(tmp.name) / 'out'
        self.path = self.out / 'arm32.pack'

    def pack(self, *flags, pin_sink=None):
        argv = ['pack_android.py', str(self.dump), '--experimental-arm32', '--in-process', '--out', str(self.out), *flags]
        with mock.patch.object(sys, 'argv', argv), contextlib.redirect_stdout(io.StringIO()) as log:
            pack_android.main(arm32_pin_sink=pin_sink)
        return log.getvalue()


class Inputs(Fixture):
    def test_flags_and_output_isolation(self):
        with self.assertRaisesRegex(SystemExit, 'unmodified'):
            self.pack('--modules', 'main,sdk')
        with self.assertRaisesRegex(SystemExit, 'outside'):
            self.pack('--out', str(self.dump / 'cache'))
        self.out.mkdir()
        (self.out / 'main.patched.bin').touch()
        with self.assertRaisesRegex(SystemExit, 'separate'):
            self.pack()
        self.assertFalse(self.path.exists())

    def test_reject_arm64_and_missing_sdk(self):
        self.meta[12] |= 1
        (self.exe / 'main.npdm').write_bytes(self.meta)
        with self.assertRaisesRegex(cache.Error, '32-bit process'):
            cache.sources(self.dump, None, bytes(32))
        self.meta[12] = 4
        (self.exe / 'main.npdm').write_bytes(self.meta)
        (self.exe / 'sdk').unlink()
        with self.assertRaisesRegex(cache.Error, 'expected main'):
            cache.sources(self.dump, None, bytes(32))

    def test_source_selection(self):
        with self.assertRaisesRegex(cache.Error, 'missing'):
            cache.sources(self.dump, 1, bytes(32))
        update = self.dump / 'updates/65536/exefs'
        update.mkdir(parents=True)
        (update / 'main').write_bytes(module(0))
        self.meta[146] = 2
        (update / 'main.npdm').write_bytes(self.meta)
        with self.assertRaisesRegex(cache.Error, 'program ID'):
            cache.sources(self.dump, None, bytes(32))
        self.assertEqual(len(cache.sources(self.dump, 0, bytes(32))[2]), 2)


@unittest.skipUnless(os.environ.get('PN_A32_PACK_LIB'), 'build the optional ARM32 packer library first')
class Native(Fixture):
    def test_launch_pin_requires_fresh_translation(self):
        self.pack()
        pins = []
        original = self.path.read_bytes()
        with self.assertRaisesRegex(SystemExit, 'fresh translation'):
            self.pack('--keep-code', pin_sink=pins.append)
        # A valid checksum is insufficient evidence of trusted creation.
        changed = bytearray(original)
        changed[-33] ^= 1
        changed[-32:] = hashlib.sha256(changed[:-32]).digest()
        self.path.write_bytes(changed)
        self.assertIn('built', self.pack(pin_sink=pins.append))
        self.assertEqual(self.path.read_bytes(), original)
        self.assertEqual(pins, [struct.pack('<QI', 0x0100000000010000, 0) +
                                original[36:68] + hashlib.sha256(original).digest()])
        self.assertEqual(list(self.out.iterdir()), [self.path])

    def test_pin_not_delivered_for_replaced_staged_bytes(self):
        pins = []
        write = cache.write_pack

        def wrong_digest(*args):
            write(*args)
            return bytes(32)

        with mock.patch.object(cache, 'write_pack', wrong_digest):
            with self.assertRaisesRegex(SystemExit, 'failed verification'):
                self.pack(pin_sink=pins.append)
        self.assertFalse(pins)
        self.assertFalse(self.path.exists())

    def test_reuse_without_translation(self):
        with self.assertRaisesRegex(SystemExit, 'missing'):
            self.pack('--keep-code')
        self.assertIn('built', self.pack('--code-only'))
        self.assertEqual(list(self.out.iterdir()), [self.path])
        with mock.patch.object(cache, 'write_pack', side_effect=AssertionError):
            self.assertIn('reused', self.pack())
            self.assertIn('reused', self.pack('--keep-code'))

    def test_raw_nup_matches_directory(self):
        self.pack()
        nup = self.dump.with_suffix('.nup')
        subprocess.run([sys.executable, str(ROOT / 'packer/nup_pack.py'), str(self.dump), str(nup), '--raw'],
                       check=True, stdout=subprocess.PIPE)
        self.dump = nup
        self.assertIn('reused', self.pack('--keep-code'))

    def test_invalidation(self):
        self.pack()
        lib, _ = cache.native()
        with mock.patch.object(cache, 'native', return_value=(lib, bytes(32))):
            with self.assertRaisesRegex(SystemExit, 'stale'):
                self.pack('--keep-code')
        with mock.patch.object(cache, 'RUNTIME_ABI', cache.RUNTIME_ABI + 1):
            with self.assertRaisesRegex(SystemExit, 'stale'):
                self.pack('--keep-code')
        self.meta[24] = 1
        (self.exe / 'main.npdm').write_bytes(self.meta)
        with self.assertRaisesRegex(SystemExit, 'stale'):
            self.pack('--keep-code')
        self.assertIn('built', self.pack())
        raw = module(1)
        raw[-1] ^= 1   # same length and build ID
        (self.exe / 'sdk').write_bytes(raw)
        with self.assertRaisesRegex(SystemExit, 'stale'):
            self.pack('--keep-code')
        self.assertIn('built', self.pack())

    def test_invalid_output_and_rebuild(self):
        self.pack()
        original = self.path.read_bytes()
        code = bytearray(original)
        code[-36] ^= 1
        index = bytearray(original[:-32])
        offset = cache.HEADER.size + 32 + len(self.meta) + cache.MODULE.size + len(module(0))
        index[offset] ^= 1
        for bad in (original[:56], original[:-1], original + b'x', index + hashlib.sha256(index).digest(), code):
            self.path.write_bytes(bad)
            with self.assertRaisesRegex(SystemExit, 'damaged'):
                self.pack('--keep-code')
            self.assertEqual(self.path.read_bytes(), bad)
        self.assertIn('built', self.pack())
        self.assertEqual(self.path.read_bytes(), original)

    def test_failed_replacement_preserves_old_pack(self):
        self.pack()
        original = self.path.read_bytes()
        raw = module(0)
        raw[266] = 0
        (self.exe / 'main').write_bytes(raw)
        with self.assertRaisesRegex(SystemExit, 'MOD0'):
            self.pack()
        (self.exe / 'main').write_bytes(module(0))
        with mock.patch.object(cache, 'RUNTIME_ABI', 2), mock.patch.object(cache, 'write_pack'):
            with self.assertRaisesRegex(SystemExit, 'failed verification'):
                self.pack()
        self.assertEqual(self.path.read_bytes(), original)
        self.assertEqual(list(self.out.iterdir()), [self.path])


if __name__ == '__main__':
    unittest.main()
