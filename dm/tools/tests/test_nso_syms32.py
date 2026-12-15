"""nso_syms.dynsyms on a 32-bit (AArch32) module, whose dynamic table and symbols are Elf32's."""
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import a32_fixture as fx   # noqa: E402
import nso   # noqa: E402
import nso_syms   # noqa: E402


class Dynsyms32(unittest.TestCase):
    def test_names_definedness_and_binding(self):
        raw, _ = fx.module([0xE12FFF1E], symbols=[('glslcCompile', 0, True), ('nnMain', fx.CODE, True), ('weak', 0, True, True)])
        self.assertEqual(nso_syms.dynsyms(bytes(nso.load(raw).image)), [('glslcCompile', False, 1), ('nnMain', True, 1), ('weak', False, 2)])


if __name__ == '__main__':
    unittest.main()
