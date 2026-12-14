"""The a32 translator's data-processing, branch and condition translation, differential against Unicorn (A32 run vs the
translated A64 run from the same state). PC test bench only: skipped without Unicorn."""
import random
import unittest

import a32_diff as D
from a32_diff import dp_imm, dp_reg, dp_rsr
from a32.ctx import Exit, NEXT_PC

RUNS = 40
OPS = list(D.DP)
TESTS = ('tst', 'teq', 'cmp', 'cmn')


def forms(rng):
    """(name, word) for every data-processing op in the imm, reg-imm-shift and reg-reg-shift forms, S 0 and 1"""
    out = []
    for op in OPS:
        for s in ((1,) if op in TESTS else (0, 1)):
            n = 0 if op in ('mov', 'mvn') else 1
            d = 0 if op in TESTS else 2
            for rot in (0, 1, 4, 15):
                out.append((f'{op} s{s} imm rot{rot}', dp_imm(op, s, n, d, rot, rng.getrandbits(8))))
            for sh in D.SHIFT:
                for imm5 in (0, 1, 7, 31):
                    out.append((f'{op} s{s} {sh} #{imm5}', dp_reg(op, s, n, d, 3, sh, imm5)))
                out.append((f'{op} s{s} {sh} r4', dp_rsr(op, s, n, d, 3, sh, 4)))
    return out


@unittest.skipIf(D.U is None, 'Unicorn is not installed (PC test bench only)')
class DataProcessing(unittest.TestCase):
    @classmethod
    def setUpClass(cls): cls.r = D.Runner()

    def check(self, words, runs=RUNS, seed=1, tweak=None):
        rng = random.Random(seed)
        for k in range(runs):
            st = D.random_state(rng, mem=False)
            if tweak: st = tweak(st, rng)
            want, got = D.same(self.r, words, st)
            self.assertEqual(got, want, f'state {k}: regs {[hex(x) for x in st.regs]} nzcv {st.nzcv:#x}')

    def shift_amounts(self, st, rng):   # r4 low byte: 0, 1-31, 32, 33-63, 64+, with random upper bits
        regs = list(st.regs)
        regs[4] = rng.getrandbits(24) << 8 | rng.choice((0, 1, 5, 31, 32, 33, 63, 64, 100, 255))
        return st._replace(regs=tuple(regs))

    def test_every_form(self):
        for name, w in forms(random.Random(7)):
            with self.subTest(name):
                self.check([w], tweak=self.shift_amounts)

    def test_conditions(self):
        for c in D.CONDS:
            with self.subTest(c):
                self.check([dp_reg('add', 1, 1, 2, 3, 'lsl', 0, c), dp_imm('mov', 0, 0, 5, 0, 7, c)], runs=30)

    def test_shifter_carry_out(self):   # Review Focus 1: rotated immediate sets C from bit 31; lsl #0 keeps C
        self.check([dp_imm('mov', 1, 0, 0, 1, 0x02)])   # mov r0, #0x80000000 (ror 2): C = 1
        self.check([dp_imm('and', 1, 1, 0, 0, 0xFF)])   # rot 0: C unchanged
        self.check([dp_reg('mov', 1, 0, 0, 3, 'lsl', 0)])   # lsl #0: C unchanged
        self.check([dp_reg('mov', 1, 0, 0, 3, 'ror', 0)])   # rrx

    def test_pc_operand(self):   # Review Focus 3: pc reads as this instruction's address + 8
        r = self.r
        for w in (dp_reg('add', 0, 15, 0, 1), dp_reg('add', 0, 1, 0, 15), dp_reg('mov', 0, 0, 0, 15, 'lsr', 2)):
            want = r.run_a32([w], D.random_state(random.Random(3), mem=False))
            got = r.run_a64(D.translate([w]), D.random_state(random.Random(3), mem=False))
            self.assertEqual(got.regs, want.regs)


@unittest.skipIf(D.U is None, 'Unicorn is not installed (PC test bench only)')
class Branches(unittest.TestCase):
    @classmethod
    def setUpClass(cls): cls.r = D.Runner()

    def run1(self, words, regs=None):
        st = D.random_state(random.Random(5), mem=False)
        if regs:
            rr = list(st.regs)
            for k, v in regs.items(): rr[k] = v
            st = st._replace(regs=tuple(rr))
        return self.r.run_a64(D.translate(words), st)

    def test_bl_sets_lr_and_exits_to_target(self):
        got = self.run1([D.b(D.A32_CODE, D.A32_CODE + 0x100, link=True)])
        self.assertEqual(got.regs[14], D.A32_CODE + 4)
        self.assertEqual(got.exit, (Exit.LOOKUP, 0, D.A32_CODE + 0x100))

    def test_bx_lr_exits_lookup(self):
        got = self.run1([D.bx(14)], {14: 0x123458})
        self.assertEqual(got.exit, (Exit.LOOKUP, 0, 0x123458))

    def test_interworking_odd_target(self):   # Review Focus 2: an odd bx/blx/mov-pc target exits THUMB, not a jump
        self.assertEqual(self.run1([D.bx(3)], {3: 0x123459}).exit[0], Exit.THUMB)
        self.assertEqual(self.run1([D.blx(3)], {3: 0x123459}).exit[0], Exit.THUMB)
        self.assertEqual(self.run1([dp_reg('mov', 0, 0, 15, 3)], {3: 0x123459}).exit[0], Exit.THUMB)
        got = self.run1([dp_reg('mov', 0, 0, 15, 3)], {3: 0x123458})
        self.assertEqual(got.exit, (Exit.LOOKUP, 0, 0x123458))

    def test_blx_reg_lr_is_next_and_target_read_first(self):   # blx lr: target is the old lr
        got = self.run1([D.blx(14)], {14: 0x2000})
        self.assertEqual((got.regs[14], got.exit), (D.A32_CODE + 4, (Exit.LOOKUP, 0, 0x2000)))

    def test_conditional_branch_not_taken_falls_through(self):
        got = self.run1([D.b(D.A32_CODE, D.A32_CODE + 0x100, 'eq')], None)
        st = D.random_state(random.Random(5), mem=False)
        want = D.A32_CODE + 0x100 if st.nzcv & 0x40000000 else D.A32_CODE + 4
        self.assertEqual(got.exit, (Exit.LOOKUP, 0, want))

    def test_direct_branch_to_known_target(self):
        from a32.translate import translate_block
        words = [D.b(D.A32_CODE, D.A32_CODE + 8), dp_imm('mov', 0, 0, 0, 0, 1), dp_imm('mov', 0, 0, 1, 0, 2)]
        blk = translate_block(words, D.A32_CODE, D.HOST, D.STUB, lambda g: None)
        got = self.r.run_a64(blk, D.random_state(random.Random(1), mem=False))
        self.assertEqual(got.regs[1], 2)   # the b went to the third instruction inside the block, skipping r0 = 1
        self.assertNotEqual(got.regs[0], 1)

    def test_fallthrough_exit(self):
        got = self.run1([dp_imm('mov', 0, 0, 0, 0, 1)])
        self.assertEqual(got.exit, (Exit.LOOKUP, 0, D.A32_CODE + 4))

    def test_undef_exits(self):
        got = self.run1([0xE7F000F0])
        self.assertEqual(got.exit, (Exit.UNDEF, 0xE7F000F0, D.A32_CODE))

    def test_flag_setting_pc_write_is_undef(self):   # subs pc, lr: exception return, not user code
        self.assertEqual(self.run1([dp_imm('sub', 1, 14, 15, 0, 4)]).exit[0], Exit.UNDEF)


if __name__ == '__main__':
    unittest.main()
