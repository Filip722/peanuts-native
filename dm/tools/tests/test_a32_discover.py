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

    def test_relative_offset_table(self):   # adr rT, table; ldr rI, [rT, rI, lsl #2]; add pc, rT, rI: entries are offsets from the table (subsdk0 of Pikmin 3 Deluxe)
        w = [0xE3500003, 0x8A00000E, 0xE28F1004, 0xE7910100, 0xE081F000,   # cmp r0, #3; bhi default; add r1, pc, #4; ldr r0, [r1, r0, lsl #2]; add pc, r1, r0
             0x10, 0x18, 0x20, 0x28]                                       # the table: offsets from its own start
        for k in range(1, 5): w += [0xE3A00000 | k, BX_LR]                 # the cases: mov r0, #k; bx lr
        w += [0xE3A00000, BX_LR]                                           # default
        raw, _ = fx.module(w, symbols=[('f', fx.CODE, True)])
        m = nso.load(raw, 'reltable'); img = bytes(m.image)
        got = discover(read_module32(img), img, m.segments[0])
        for i in (9, 11, 13, 15, 17): self.assertIn(fx.CODE + 4 * i, got, i)
        for i in range(5, 9): self.assertNotIn(fx.CODE + 4 * i, got, i)

    def _table_shape(self, prefix):
        """prefix (callables of the default's index → a word, or words) then a table of 4 offsets from its own start, 4 cases and a default:
        → (whether discovery found every case, the table words it took as code)"""
        n = len(prefix); cases = [n + 4 + 2 * k for k in range(4)]; default = n + 12
        w = [x(default) if callable(x) else x for x in prefix] + [4 * (c - n) for c in cases]
        for k in range(4): w += [0xE3A00001 + k, BX_LR]
        w += [0xE3A00000, BX_LR]
        raw, _ = fx.module(w, symbols=[('f', fx.CODE, True)])
        m = nso.load(raw, 'shape'); img = bytes(m.image)
        got = discover(read_module32(img), img, m.segments[0])
        return all(fx.CODE + 4 * c in got for c in cases), [i for i in range(n, n + 4) if fx.CODE + 4 * i in got]

    def test_relative_table_shapes(self):   # the forms the compiler gives the same table (Pikmin 3 Deluxe's modules)
        b = lambda cond, at: (lambda d: cond << 28 | 0x0A000000 | ((d - at - 2) & 0xFFFFFF))
        shapes = {
            'an instruction between the load and the jump; another value register':   # bhi; adr r1; ldr r2, [r1, r0, lsl #2]; mov r0, #5; add pc, r1, r2
                [0xE3500003, b(8, 1), 0xE28F1008, 0xE7912100, 0xE3A00005, 0xE081F002],
            'bls to the table, b to the default':                                       # cmp; bls 3; b default; adr; ldr; add pc
                [0xE3500003, 0x9A000000, b(14, 2), 0xE28F1004, 0xE7910100, 0xE081F000],
            'four instructions between the load and the jump, the index overwritten among them (vfprintf)':   # cmp r1; bhi; adr r2; ldr r3, [r2, r1, lsl #2]; ...; add pc, r2, r3
                [0xE3510003, b(8, 1), 0xE28F2014, 0xE7923101, 0xE59D1030, 0xE3A00000, 0xE0800000, 0xE58D0010, 0xE082F003],
            'stores between the cmp and the table code':                                # cmp r0; str x3; bhi; adr; ldr; add pc
                [0xE3500003, 0xE58D4000, 0xE58D4004, 0xE58D4008, b(8, 4), 0xE28F1004, 0xE7910100, 0xE081F000],
            'the index copied after the bound':                                         # cmp r0; bhi; mov r2, r0; adr r1; ldr r0, [r1, r2, lsl #2]; add pc
                [0xE3500003, b(8, 1), 0xE1A02000, 0xE28F1004, 0xE7910102, 0xE081F000],
            'the index stored between the cmp and the table code (main of Pikmin 3 Deluxe)':   # cmp r0; strb r0, [sp, #0x59]; str r1, [r2, #0x200]!; bhi; adr; ldr; add pc
                [0xE3500003, 0xE5CD0059, 0xE5A21200, b(8, 3), 0xE28F1004, 0xE7910100, 0xE081F000],
            'bxhi lr: a conditional return for the default':                            # cmp; bxhi lr; adr; ldr; add pc
                [0xE3500003, 0x812FFF1E, 0xE28F1004, 0xE7910100, 0xE081F000],
        }
        for what, prefix in shapes.items():
            found, table = self._table_shape(prefix)
            self.assertTrue(found, what); self.assertEqual(table, [], what)

    def test_vfp_between_the_load_and_the_jump(self):   # a VFP instruction's d/n/m are its own registers, not core ones (main+0xf9b084 of Pikmin 3 Deluxe)
        b = lambda cond, at: (lambda d: cond << 28 | 0x0A000000 | ((d - at - 2) & 0xFFFFFF))
        # cmp r0, #3; bhi default; adr r1, table; ldr r0, [r1, r0, lsl #2]; vmov.f32 s0, s26; add pc, r1, r0
        found, table = self._table_shape([0xE3500003, b(8, 1), 0xE28F1008, 0xE7910100, 0xEEB00A4D, 0xE081F000])
        self.assertTrue(found); self.assertEqual(table, [])
        # vmov r0, s0 in its place writes the entry's register: no table
        found, _ = self._table_shape([0xE3500003, b(8, 1), 0xE28F1008, 0xE7910100, 0xEE100A10, 0xE081F000])
        self.assertFalse(found)

    def test_division_ladder(self):   # compiler-rt's __udivsi3: bx into an unrolled ladder, 12 bytes a step back from its end by clz(a) - clz(b)
        w = [0xE16FCF10, 0xE16F3F11, 0xE043300C, 0xE28FCF64,   # clz ip, r0; clz r3, r1; sub r3, r3, ip; add ip, pc, #400 (the ladder's end, word 105)
             0xE04CC103, 0xE04CC183, 0xE3A03000, 0xE12FFF1C]   # sub ip, ip, r3, lsl #2; sub ip, ip, r3, lsl #3; mov r3, #0; bx ip
        w += [BX_LR] * 4 + [0xE1A00000] * 93 + [BX_LR]       # unreached; the ladder's 31 steps (words 12..104); its end
        raw, _ = fx.module(w, symbols=[('f', fx.CODE, True)])
        m = nso.load(raw, 'ladder'); img = bytes(m.image)
        got = discover(read_module32(img), img, m.segments[0])
        for i in (12, 15, 102, 105): self.assertIn(fx.CODE + 4 * i, got, i)
        self.assertNotIn(fx.CODE + 4 * 8, got)

    def test_pc_relative_literal(self):   # ldr r1, [pc, #4]; add r1, pc, r1: a function's address made position-independent (main of Pikmin 3 Deluxe)
        def found(add, between):
            w = [0xE59F1004 if not between else 0xE59F1008] + between + [add, BX_LR, 0, BX_LR, BX_LR, BX_LR, BX_LR]
            lit = 3 + len(between); add_at = 1 + len(between)
            w[lit] = (4 * 7 + 4 * len(between)) - (4 * add_at + 8)   # the function at word 7 (+ the instructions between)
            raw, _ = fx.module(w, symbols=[('f', fx.CODE, True)])
            m = nso.load(raw, 'lit'); img = bytes(m.image)
            return fx.CODE + 4 * (7 + len(between)) in discover(read_module32(img), img, m.segments[0])
        self.assertTrue(found(0xE08F1001, []))             # add r1, pc, r1
        self.assertTrue(found(0xE081100F, []))             # add r1, r1, pc
        self.assertTrue(found(0xE08F1001, [0xE3A02000]))   # mov r2, #0 between: r1 kept
        self.assertFalse(found(0xE08F1001, [0xE3A01000]))  # mov r1, #0 between: no longer the literal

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
