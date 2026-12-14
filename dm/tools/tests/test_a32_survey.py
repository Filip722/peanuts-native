"""The 32-bit module reader and survey (dm/tools/a32/nso32.py, survey.py) on modules built by a32_fixture: no game files."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import nso   # noqa: E402
import a32_fixture as fx   # noqa: E402
from a32.nso32 import read_module32, npdm_info   # noqa: E402
from a32.survey import census   # noqa: E402

ADD_R0_R1_R2, BX_LR = 0xE0810002, 0xE12FFF1E


class Module32(unittest.TestCase):
    def setUp(self):
        raw, self.data_at = fx.module([ADD_R0_R1_R2, BX_LR], symbols=[('f', fx.CODE, True), ('imp', 0, True)],
                                      relocs=[(fx.DATA + 0x800, fx.R_ARM_RELATIVE, 0), (fx.DATA + 0x804, fx.R_ARM_JUMP_SLOT, 2)],
                                      init_array=[fx.CODE], exidx=[(fx.CODE, 1)])
        self.m = nso.load(raw, 'fixture')
        self.mod = read_module32(bytes(self.m.image))

    def test_symbols(self):
        self.assertEqual([(s.name, s.value, s.defined) for s in self.mod.symbols], [('f', fx.CODE, True), ('imp', 0, False)])

    def test_relocations(self):
        self.assertEqual([(r.offset, r.type, r.sym) for r in self.mod.relocs],
                         [(fx.DATA + 0x800, fx.R_ARM_RELATIVE, 0), (fx.DATA + 0x804, fx.R_ARM_JUMP_SLOT, 2)])

    def test_init_array(self):
        self.assertEqual(self.mod.init_array, [fx.CODE])

    def test_exidx_from_mod0_and_its_functions(self):
        lo, hi = self.mod.exidx
        self.assertEqual(hi - lo, 8)
        self.assertEqual(self.mod.exidx_functions, [fx.CODE])

    def test_census_counts_forms_in_text(self):
        c = census(bytes(self.m.image), self.m.segments)
        self.assertEqual((c['arm_ADD_reg'], c['arm_BX']), (1, 1))

    def test_census_counts_undecoded(self):
        m = nso.load(fx.module([0xE1501001])[0])   # cmp r0, r1 with should-be-zero bits 15:12 = 1: no pattern takes it
        self.assertGreaterEqual(census(bytes(m.image), m.segments)['(undecoded)'], 1)


class Npdm(unittest.TestCase):
    def test_32bit_type_2(self):
        i = npdm_info(fx.npdm(0x04, 0x1234, 0x80000))
        self.assertEqual((i.is64, i.as_type, i.system_resource_size, i.main_stack), (False, 2, 0x1234, 0x80000))

    def test_64bit(self):
        self.assertTrue(npdm_info(fx.npdm(0x01 | 3 << 1)).is64)

    def test_not_meta(self):
        with self.assertRaises(ValueError): npdm_info(b'XXXX' + bytes(0x7C))


if __name__ == '__main__':
    unittest.main()
