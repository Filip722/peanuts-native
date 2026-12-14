"""a32 code discovery on fixture modules: jump tables of both A32 forms, pointers in data (R_ARM_RELATIVE, R_ARM_ABS32),
.ARM.exidx entries, and literal data after a return left out. Standard library only."""
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import nso   # noqa: E402
import a32_fixture as fx   # noqa: E402
from a32.nso32 import read_module32   # noqa: E402
from a32.discover import discover   # noqa: E402
from a32_prog import program   # noqa: E402

BX_LR = 0xE12FFF1E


def build_prog(with_fptr_reloc=True):
    """the fixture program as a module: returns (image, Module32, text segment, labels)"""
    p = program()
    _, data_at = fx.module(p.assemble(fx.CODE, {'buf': 0, 'fptr': 0})[0], data_words=[0, 0, 0])
    extra = {'buf': data_at, 'fptr': data_at + 8}
    words, L = p.assemble(fx.CODE, extra)
    rel = [(L[k], fx.R_ARM_RELATIVE, 0) for k in ('lit_fptr', 'lit_buf')]
    rel += [(L['sw_table'] + 4 * i, fx.R_ARM_RELATIVE, 0) for i in range(3)]
    if with_fptr_reloc: rel.append((extra['fptr'], fx.R_ARM_RELATIVE, 0))
    raw, at = fx.module(words, symbols=[('main', L['main'], True), ('call_via', L['call_via'], True), ('call_svc', L['call_svc'], True)],
                        relocs=rel, data_words=[0, 0, L['hidden']])
    assert at == data_at
    m = nso.load(raw, 'fixture')
    img = bytes(m.image)
    return img, read_module32(img), m.segments[0], L


class Discover(unittest.TestCase):
    def test_jump_table_cases_and_not_the_table(self):
        img, mod, text, L = build_prog()
        got = discover(mod, img, text)
        for k in ('main', 'fib', 'sw', 'sw0', 'sw1', 'sw2', 'sw_default', 'sw_add', 'sa0', 'sa1', 'jmpdemo', 'after',
                  'setjmp_like', 'longjmp_like'):
            self.assertIn(L[k], got, k)
        for i in range(3): self.assertNotIn(L['sw_table'] + 4 * i, got)
        for i in range(2): self.assertIn(L['sa_table'] + 4 * i, got)   # add pc, pc form: the cases are branch words
        self.assertNotIn(L['lit_fptr'], got)
        self.assertNotIn(L['lit_buf'], got)
        self.assertNotIn(L['junk'], got)

    def test_entry_word(self):
        img, mod, text, L = build_prog()
        self.assertIn(0, discover(mod, img, text))   # the module's first word, the branch over MOD0

    def test_relative_pointer_in_data(self):
        img, mod, text, L = build_prog()
        self.assertIn(L['hidden'], discover(mod, img, text))
        img, mod, text, L = build_prog(with_fptr_reloc=False)
        self.assertNotIn(L['hidden'], discover(mod, img, text))

    def test_abs32_pointer_in_data(self):
        f = fx.CODE + 4
        for reloc, expect in ((True, True), (False, False)):
            rel = [(0, fx.R_ARM_ABS32, 2)] if reloc else []
            raw, at = fx.module([BX_LR, BX_LR], symbols=[('main', fx.CODE, True), ('obj', fx.CODE, False)], data_words=[4])
            if reloc:
                raw, at = fx.module([BX_LR, BX_LR], symbols=[('main', fx.CODE, True), ('obj', fx.CODE, False)],
                                    relocs=[(at, fx.R_ARM_ABS32, 2)], data_words=[4])   # obj + 4 (REL: addend in place)
            m = nso.load(raw, 'fixture')
            img = bytes(m.image)
            self.assertEqual(f in discover(read_module32(img), img, m.segments[0]), expect)

    def test_exidx_entry(self):
        f = fx.CODE + 4
        for ex, expect in (([(f, 1)], True), ([], False)):
            m = nso.load(fx.module([BX_LR, BX_LR], symbols=[('main', fx.CODE, True)], exidx=ex)[0], 'fixture')
            img = bytes(m.image)
            self.assertEqual(f in discover(read_module32(img), img, m.segments[0]), expect)

    def test_odd_pointer_is_thumb_not_code(self):   # a Thumb target is reported, never translated as A32
        from a32.discover import discover_report
        raw, at = fx.module([BX_LR, BX_LR], symbols=[('main', fx.CODE, True), ('t', fx.CODE + 5, True)])
        m = nso.load(raw, 'fixture')
        img = bytes(m.image)
        rep = discover_report(read_module32(img), img, m.segments[0])
        self.assertIn(fx.CODE + 5, rep.thumb)
        self.assertNotIn(fx.CODE + 4, rep.reached)


if __name__ == '__main__':
    unittest.main()
