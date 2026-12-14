"""pack_android.py's 32-bit branch: a 32-bit game's modules go through the a32 translator, not patch_nso.py."""
import os
import struct
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'scripts'))
sys.path.insert(0, str(REPO / 'dm/tools'))
sys.path.insert(0, str(REPO / 'dm/tools/tests'))
import pack_android   # noqa: E402
import a32_fixture as fx   # noqa: E402


def synthetic_module():
    raw, _ = fx.module([0xE3A00007, 0xE12FFF1E], symbols=[('f', fx.CODE, True)], data_words=[1, 2])   # f: mov r0, #7; bx lr
    return raw


class A32Pack(unittest.TestCase):
    def test_is_32bit(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'main.npdm'
            p.write_bytes(fx.npdm(0x04)); self.assertTrue(pack_android.is_32bit(p))
            p.write_bytes(fx.npdm(0x05)); self.assertFalse(pack_android.is_32bit(p))

    def test_rewrite_a32_writes_the_module_files_and_its_key(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d); src = d / 'main'; src.write_bytes(synthetic_module()); out = d / 'pack'; out.mkdir()
            pack_android.rewrite_a32({'main': src}, out, in_process=True)
            for ext in ('patched.bin', 'a32code', 'a32table', 'a32.log', 'android.key'):
                self.assertTrue((out / f'main.{ext}').is_file(), ext)
            self.assertEqual((out / 'main.patched.bin').read_bytes()[:4], b'A32I')   # the guest image, as the host maps it
            self.assertEqual((out / 'main.a32code').read_bytes()[:4], b'A32C')
            self.assertTrue((out / 'main.android.key').read_text().startswith('a32-'))
            self.assertFalse((out / '.rewrite-main').exists())

    def test_rewrite_a32_keeps_an_up_to_date_module(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d); src = d / 'main'; src.write_bytes(synthetic_module()); out = d / 'pack'; out.mkdir()
            pack_android.rewrite_a32({'main': src}, out, in_process=True)
            t = (out / 'main.a32code').stat().st_mtime_ns
            os.utime(out / 'main.a32code', ns=(t - 10**9, t - 10**9))
            pack_android.rewrite_a32({'main': src}, out, in_process=True)
            self.assertEqual((out / 'main.a32code').stat().st_mtime_ns, t - 10**9)   # kept, not translated again
            src.write_bytes(synthetic_module()[:-4] + struct.pack('<I', 9))           # another module file: translated again
            pack_android.rewrite_a32({'main': src}, out, in_process=True)
            self.assertNotEqual((out / 'main.a32code').stat().st_mtime_ns, t - 10**9)

    def test_nros_are_refused(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d); src = d / 'x.nro'; src.write_bytes(b'NRO0'); out = d / 'pack'; out.mkdir()
            with self.assertRaises(pack_android.Error): pack_android.rewrite_a32({'x.nro': src}, out, in_process=True)


if __name__ == '__main__':
    unittest.main()
