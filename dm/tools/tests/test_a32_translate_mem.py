"""The a32 translator's loads, stores, exclusives and barriers, differential against Unicorn's A32 where the result is
architectural. PC test bench only: skipped without Unicorn."""
import random
import struct
import unittest

import a32_diff as D
from a32 import a64 as A
from a32.ctx import Exit

CO = D.CONDS


def ldst(load, byte, p, u, w, n, t, imm12, c='al'):
    return CO[c] << 28 | 0b010 << 25 | p << 24 | u << 23 | byte << 22 | w << 21 | load << 20 | n << 16 | t << 12 | imm12


def ldst_r(load, byte, p, u, w, n, t, m, shift='lsl', imm5=0, c='al'):
    return CO[c] << 28 | 0b011 << 25 | p << 24 | u << 23 | byte << 22 | w << 21 | load << 20 | n << 16 | t << 12 | imm5 << 7 | D.SHIFT[shift] << 5 | m


def extra(load, op2, p, u, w, n, t, imm8=None, m=None, c='al'):
    """LDRH/STRH (op2 1), LDRSB or LDRD (2), LDRSH or STRD (3): imm8 or register m"""
    i = imm8 is not None
    low = (imm8 & 0xF) if i else m
    high = (imm8 >> 4) if i else 0
    return CO[c] << 28 | p << 24 | u << 23 | i << 22 | w << 21 | load << 20 | n << 16 | t << 12 | high << 8 | 1 << 7 | op2 << 5 | 1 << 4 | low


def ldm(load, mode, w, n, regs, c='al'):
    p, u = {'IA': (0, 1), 'IB': (1, 1), 'DA': (0, 0), 'DB': (1, 0)}[mode]
    return CO[c] << 28 | 0b100 << 25 | p << 24 | u << 23 | w << 21 | load << 20 | n << 16 | sum(1 << r for r in regs)


def ldrex(d, n, size=''): return 0xE0000000 | {'': 0x01900F9F, 'b': 0x01D00F9F, 'h': 0x01F00F9F, 'd': 0x01B00F9F}[size] | n << 16 | d << 12
def strex(d, m, n, size=''): return 0xE0000000 | {'': 0x01800F90, 'b': 0x01C00F90, 'h': 0x01E00F90, 'd': 0x01A00F90}[size] | n << 16 | d << 12 | m


def pointed(st, rng, base=1, align=4, idx=3):
    """r<base> inside the data window (aligned), r<idx> a small index"""
    regs = list(st.regs)
    regs[base] = D.DATA + 0x4000 + rng.randrange(0, 0x8000 // align) * align
    regs[idx] = rng.randrange(0, 16) * 4   # small and a multiple of 4, so ror #1 and rrx stay inside the window
    return st._replace(regs=tuple(regs))


@unittest.skipIf(D.U is None, 'Unicorn is not installed (PC test bench only)')
class LoadStore(unittest.TestCase):
    @classmethod
    def setUpClass(cls): cls.r = D.Runner()

    def check(self, words, runs=25, seed=2, align=4, base=1, carry_clear=False):
        rng = random.Random(seed)
        for k in range(runs):
            st = pointed(D.random_state(rng), rng, base=base, align=align)
            if carry_clear: st = st._replace(nzcv=st.nzcv & ~0x20000000)
            want, got = D.same(self.r, words, st)
            self.assertEqual(got.regs, want.regs, f'state {k}')
            self.assertEqual(got.nzcv, want.nzcv)
            self.assertTrue(got.mem == want.mem, f'state {k}: memory differs')

    def test_word_byte_imm_all_index_modes(self):
        for load in (0, 1):
            for byte in (0, 1):
                for p, w in ((1, 0), (1, 1), (0, 0)):
                    for u in (0, 1):
                        with self.subTest(load=load, byte=byte, p=p, u=u, w=w):
                            self.check([ldst(load, byte, p, u, w, 1, 2, 0x24)])

    def test_word_byte_register_offsets(self):
        for load in (0, 1):
            for byte in (0, 1):
                for sh, imm5 in (('lsl', 0), ('lsl', 2), ('lsr', 1), ('asr', 3), ('ror', 1), ('ror', 0)):
                    with self.subTest(load=load, byte=byte, sh=sh, imm5=imm5):
                        self.check([ldst_r(load, byte, 1, 1, 0, 1, 2, 3, sh, imm5)], carry_clear=(sh, imm5) == ('ror', 0))
                self.check([ldst_r(load, byte, 0, 0, 0, 1, 2, 3, 'lsl', 2)])   # post-index, subtract

    def test_halfword_signed_dual(self):
        for load, op2 in ((1, 1), (0, 1), (1, 2), (1, 3), (0, 2), (0, 3)):   # ldrh strh ldrsb ldrsh ldrd strd
            for p, w in ((1, 0), (1, 1), (0, 0)):
                with self.subTest(load=load, op2=op2, p=p, w=w, form='imm'):
                    self.check([extra(load, op2, p, 1, w, 1, 4, imm8=0x18)])
                with self.subTest(load=load, op2=op2, p=p, w=w, form='reg'):
                    self.check([extra(load, op2, p, 0, w, 1, 4, m=3)])

    def test_ldm_stm_all_modes(self):
        for load in (0, 1):
            for mode in ('IA', 'IB', 'DA', 'DB'):
                for w in (0, 1):
                    with self.subTest(load=load, mode=mode, w=w):
                        self.check([ldm(load, mode, w, 1, [0, 2, 4, 5, 9, 14])])

    def test_push_pop(self):
        self.check([ldm(0, 'DB', 1, 13, [4, 5, 6, 14])], base=13)   # push {r4-r6, lr}
        self.check([ldm(1, 'IA', 1, 13, [4, 5, 6])], base=13)       # pop {r4-r6}

    def test_unaligned_word_load(self):
        self.check([ldst(1, 0, 1, 1, 0, 1, 2, 0x21)])

    def test_condition_fail_writeback(self):   # Review Focus 4: a failed condition changes nothing, writeback included
        for c in ('eq', 'ne', 'cs', 'mi', 'ge', 'gt'):
            with self.subTest(c=c):
                self.check([ldst(1, 0, 1, 1, 1, 1, 2, 0x8, c), ldm(0, 'IA', 1, 1, [3, 4], c)], runs=30)

    def test_literal_load(self):   # the guest text is mapped at its own address, so the literal load reads it there
        from a32.translate import translate_block
        words = [ldst(1, 0, 1, 1, 0, 15, 0, 0), 0xE1A00000, 0xCAFEF00D]   # ldr r0, [pc, #0] (pc + 8); nop; .word
        blk = translate_block(words[:1], D.A32_CODE, D.HOST, D.STUB, lambda g: None)
        got = self.r.run_a64(blk, D.random_state(random.Random(1)), guest=words)
        self.assertEqual(got.regs[0], 0xCAFEF00D)


@unittest.skipIf(D.U is None, 'Unicorn is not installed (PC test bench only)')
class Exclusive(unittest.TestCase):
    @classmethod
    def setUpClass(cls): cls.r = D.Runner()

    def test_ldrex_strex_pair_succeeds_like_a32(self):
        for size in ('', 'b', 'h'):
            words = [ldrex(0, 1, size), D.dp_imm('add', 0, 0, 0, 0, 1), strex(2, 0, 1, size)]
            rng = random.Random(4)
            for k in range(10):
                st = pointed(D.random_state(rng), rng)
                want, got = D.same(self.r, words, st)
                self.assertEqual((got.regs, got.mem == want.mem), (want.regs, True), f'{size} state {k}')

    def test_ldrexd_strexd(self):
        words = [ldrex(4, 1, 'd'), strex(2, 4, 1, 'd')]
        rng = random.Random(6)
        for k in range(10):
            st = pointed(D.random_state(rng), rng, align=8)
            want, got = D.same(self.r, words, st)
            self.assertEqual(got.regs, want.regs)

    def test_plain_exclusives_are_ordered(self):
        """A game's spinlock takes its lock with LDREX / STREX and reads what it guards with plain loads, no DMB between: the
        Switch's cores let it pass, a phone's reorder the loads before the lock. So the exclusives carry acquire / release."""
        for size, load, store in (('', A.ldaxr(0, 1), A.stlxr(17, 3, 1)), ('b', A.ldaxrb(0, 1), A.stlxrb(17, 3, 1)),
                                  ('h', A.ldaxrh(0, 1), A.stlxrh(17, 3, 1)), ('d', A.ldaxp(4, 5, 1), A.stlxp(17, 4, 5, 1))):
            t, m = (4, 4) if size == 'd' else (0, 3)
            blk = D.translate([ldrex(t, 1, size), strex(2, m, 1, size)])
            code = struct.unpack(f'<{len(blk.code) // 4}I', blk.code)
            self.assertIn(load, code, f'LDREX{size} acquires')
            self.assertIn(store, code, f'STREX{size} releases')

    def test_exclusive_monitor_across_exit(self):   # Review Focus 5: every exit clears the monitor
        blk = D.translate([D.dp_imm('mov', 0, 0, 0, 0, 1)])
        code = struct.unpack(f'<{len(blk.code) // 4}I', blk.code)
        self.assertEqual(code[-2], 0xD5033F5F, 'clrex right before the branch to the exit stub')

    def test_barriers(self):
        for w, want in ((0xF57FF05B, 0xD5033BBF), (0xF57FF04F, 0xD5033F9F), (0xF57FF06F, 0xD5033FDF)):   # dmb ish, dsb sy, isb
            blk = D.translate([w])
            self.assertEqual(struct.unpack_from('<I', blk.code, 0)[0], want)


if __name__ == '__main__':
    unittest.main()
