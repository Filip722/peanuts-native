"""pack_android.py's 32-bit branch: a 32-bit game's modules go through the a32 translator, not patch_nso.py."""
import inspect
import os
import shutil
import struct
import subprocess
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

    def test_is_32bit_inside_a_nup(self):   # a file in a .nup is a path of its own kind (dm/tools/nup.py): only its own read_bytes finds it
        class InNup:
            def __init__(self, b): self.b = b
            def __fspath__(self): return 'game.nup:update/1/exefs/main.npdm'
            def read_bytes(self): return self.b
        self.assertTrue(pack_android.is_32bit(InNup(fx.npdm(0x04)))); self.assertFalse(pack_android.is_32bit(InNup(fx.npdm(0x05))))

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


    def test_the_pack_step_makes_a_shader_library_for_a_32_bit_game(self):   # its NVN shaders are the same as a 64-bit game's
        src = inspect.getsource(pack_android.main)
        self.assertIn('shaders = None if guest_vk or a.no_shaders else pack_shaders(', src)

    def test_the_phone_packer_has_the_translator(self):
        gradle = (REPO / 'android/app/build.gradle').read_text()
        self.assertIn("include 'dm/tools/a32/*.py'", gradle)   # tools.zip: the phone's Prepare runs dm/tools/a32
        check = (REPO / 'android/app/src/main/java/dev/nxnative/android/PackCheck.java').read_text()
        self.assertIn('n.startsWith(RewriteKey.A32)', check)   # PackCheck.tools: the files the a32 key hashes


JAVA = REPO / 'android/app/src/main/java/dev/nxnative/android'
JTEST = REPO / 'android/app/src/jvmtest/java/dev/nxnative/android/RewriteKeyJvmTest.java'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class A32KeyJvm(unittest.TestCase):
    """The launcher's RewriteKey.a32Key is pack_android.py's a32_key: a 32-bit pack Prepare made counts as current (PackCheck.code)"""
    def test_the_same_key(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d); tree = d / 'tree'; (tree / 'dm/tools/a32').mkdir(parents=True)
            for f in (REPO / 'dm/tools/a32').glob('*.py'): shutil.copyfile(f, tree / 'dm/tools/a32' / f.name)
            shutil.copyfile(REPO / 'dm/tools/nso.py', tree / 'dm/tools/nso.py')
            mod = d / 'main'; mod.write_bytes(synthetic_module())
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-d', str(d / 'classes'), str(JAVA / 'RewriteKey.java'), str(JAVA / 'KeyCache.java'), str(JTEST)],
                           check=True, capture_output=True, text=True)
            r = subprocess.run(['java', '-Da32=1', '-cp', str(d / 'classes'), 'dev.nxnative.android.RewriteKeyJvmTest', str(tree), str(mod), 'x/', 'main'],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), pack_android.a32_key(mod))
            (tree / 'dm/tools/a32/regmap.py').write_bytes(b'# another translator\n')   # another translator file: another key
            r = subprocess.run(['java', '-Da32=1', '-cp', str(d / 'classes'), 'dev.nxnative.android.RewriteKeyJvmTest', str(tree), str(mod), 'x/', 'main'],
                               capture_output=True, text=True)
            self.assertNotEqual(r.stdout.strip(), pack_android.a32_key(mod))


if __name__ == '__main__':
    unittest.main()
