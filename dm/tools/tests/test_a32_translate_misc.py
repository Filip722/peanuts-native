"""The a32 translator's multiplies, bit and extend operations, saturation, division, MOVW/MOVT, status-register moves and
system instructions. Differential against Unicorn's A32 (Q and GE compared too) where Unicorn's CPU has the instruction;
the rest by the exit or memory they produce. PC test bench only: skipped without Unicorn."""
import random
import struct
import unittest

import a32_diff as D
from a32_diff import asm
from a32 import ctx as C
from a32.ctx import Exit

RUNS = 30


def forms():
    out = [('movw', asm('arm_MOVW', d=2, v=0xBEEF)), ('movt', asm('arm_MOVT', d=2, v=0xCAFE))]
    for s in (0, 1):
        out += [(f'mul s{s}', asm('arm_MUL', S=s, d=2, m=3, n=4)), (f'mla s{s}', asm('arm_MLA', S=s, d=2, a=5, m=3, n=4))]
        for name in ('UMULL', 'SMULL', 'UMLAL', 'SMLAL'):
            out.append((f'{name} s{s}', asm(f'arm_{name}', S=s, d=2, a=5, m=3, n=4)))
    out += [('mls', asm('arm_MLS', d=2, a=5, m=3, n=4)), ('umaal', asm('arm_UMAAL', d=2, a=5, m=3, n=4))]
    for x in (0, 1):
        for y in (0, 1):
            out += [(f'smul{x}{y}', asm('arm_SMULxy', d=2, m=3, n=4, x=x, y=y)),
                    (f'smla{x}{y}', asm('arm_SMLAxy', d=2, a=5, m=3, n=4, x=x, y=y)),
                    (f'smlal{x}{y}', asm('arm_SMLALxy', d=2, a=5, m=3, n=4, x=x, y=y))]
        out += [(f'smulw{x}', asm('arm_SMULWy', d=2, m=3, n=4, y=x)), (f'smlaw{x}', asm('arm_SMLAWy', d=2, a=5, m=3, n=4, y=x))]
    for r in (0, 1):
        out += [(f'smmul r{r}', asm('arm_SMMUL', d=2, m=3, n=4, R=r)), (f'smmla r{r}', asm('arm_SMMLA', d=2, a=5, m=3, n=4, R=r)),
                (f'smmls r{r}', asm('arm_SMMLS', d=2, a=5, m=3, n=4, R=r))]
    for name in ('CLZ', 'REV', 'REV16', 'REVSH', 'RBIT'):
        out.append((name, asm(f'arm_{name}', d=2, m=3)))
    for name in ('SXTB', 'SXTH', 'UXTB', 'UXTH'):
        for r in range(4): out.append((f'{name} ror{8 * r}', asm(f'arm_{name}', d=2, m=3, r=r)))
    for name in ('SXTAB', 'SXTAH', 'UXTAB', 'UXTAH'):
        for r in (0, 2): out.append((f'{name} ror{8 * r}', asm(f'arm_{name}', d=2, n=4, m=3, r=r)))
    for lsb, width in ((0, 1), (4, 8), (16, 16), (0, 32), (31, 1)):
        out += [(f'ubfx {lsb},{width}', asm('arm_UBFX', d=2, n=3, v=lsb, w=width - 1)),
                (f'sbfx {lsb},{width}', asm('arm_SBFX', d=2, n=3, v=lsb, w=width - 1)),
                (f'bfi {lsb},{width}', asm('arm_BFI', d=2, n=3, v=(lsb + width - 1) << 5 | lsb)),
                (f'bfc {lsb},{width}', asm('arm_BFC', d=2, v=(lsb + width - 1) << 5 | lsb))]
    for name in ('SDIV', 'UDIV'):
        out.append((name, asm(f'arm_{name}', d=2, m=3, n=4)))
    for sat, sh, imm5 in ((7, 0, 0), (15, 1, 4), (0, 0, 3), (31, 1, 0), (23, 0, 8)):
        out += [(f'ssat {sat} sh{sh} {imm5}', asm('arm_SSAT', d=2, n=3, v=sat << 5 | imm5, r=sh)),
                (f'usat {sat} sh{sh} {imm5}', asm('arm_USAT', d=2, n=3, v=sat << 5 | imm5, r=sh))]
    for name in ('QADD', 'QSUB', 'QDADD', 'QDSUB'):
        out.append((name, asm(f'arm_{name}', d=2, n=3, m=4)))
    out += [('msr nzcvq', asm('arm_MSR_reg', m=0b1000, n=3)), ('msr g', asm('arm_MSR_reg', m=0b0100, n=3)),
            ('msr nzcvqg', asm('arm_MSR_reg', m=0b1100, n=3))]
    return out


@unittest.skipIf(D.U is None, 'Unicorn is not installed (PC test bench only)')
class Misc(unittest.TestCase):
    @classmethod
    def setUpClass(cls): cls.r = D.Runner()

    def check(self, words, runs=RUNS, seed=11):
        rng = random.Random(seed)
        for k in range(runs):
            st = D.random_state(rng, mem=False)
            want, got = D.same(self.r, words, st)
            self.assertEqual(got, want, f'state {k}: regs {[hex(x) for x in st.regs]} nzcv {st.nzcv:#x} q {st.q}')

    def test_every_form(self):
        for name, w in forms():
            with self.subTest(name):
                self.check([w])

    def test_mrs_reads_flags_q_ge(self):   # the other APSR bits are not compared (Unicorn reads the whole CPSR)
        w = asm('arm_MRS', d=2)
        rng = random.Random(3)
        for k in range(10):
            st = D.random_state(rng, mem=False)
            got = self.r.run_a64(D.translate([w]), st)
            self.assertEqual(got.regs[2], st.nzcv | st.q << 27 | st.ge << 16)

    def test_svc_exits(self):
        got = self.r.run_a64(D.translate([asm('arm_SVC', v=0x1F)]), D.random_state(random.Random(1), mem=False))
        self.assertEqual(got.exit, (Exit.SVC, 0x1F, D.A32_CODE + 4))

    def test_bkpt_exits(self):
        got = self.r.run_a64(D.translate([asm('arm_BKPT', v=0x1234)]), D.random_state(random.Random(1), mem=False))
        self.assertEqual(got.exit[:2], (Exit.BKPT, 0x1234))

    def test_tls_registers(self):   # mrc p15, 0, r0, c13, c0, 3 (TPIDRURO); mcr/mrc p15, 0, r1, c13, c0, 2 (TPIDRURW)
        words = [asm('arm_MRC', p=15, o=3, N=13, M=0, t=0), asm('arm_MCR', p=15, o=2, N=13, M=0, t=1),
                 asm('arm_MRC', p=15, o=2, N=13, M=0, t=2)]
        st = D.random_state(random.Random(2), mem=False)
        got, tpidrurw = self._run_ctx(D.translate(words), st, {C.TPIDRURO: 0x7700ABC0})
        self.assertEqual((got.regs[0], got.regs[2], tpidrurw), (0x7700ABC0, st.regs[1], st.regs[1]))

    def _run_ctx(self, blk, st, words):
        """run_a64 with Ctx words set when the first translated instruction runs (run_a64 clears Ctx before); returns
        (State, TPIDRURW after)"""
        u = self.r.a64
        hook = u.hook_add(D.U.UC_HOOK_CODE, lambda uc, addr, size, ud: [uc.mem_write(D.CTX + off, struct.pack('<I', v)) for off, v in words.items()],
                          begin=D.HOST, end=D.HOST)
        try:
            got = self.r.run_a64(blk, st)
        finally:
            u.hook_del(hook)
        return got, struct.unpack('<I', bytes(u.mem_read(D.CTX + C.TPIDRURW, 4)))[0]

    def test_other_coprocessor_access_is_undef(self):
        w = asm('arm_MRC', p=15, o=0, N=1, M=0, t=0)   # SCTLR: not user-readable
        got = self.r.run_a64(D.translate([w]), D.random_state(random.Random(1), mem=False))
        self.assertEqual(got.exit[0], Exit.UNDEF)


@unittest.skipIf(D.U is None, 'Unicorn is not installed (PC test bench only)')
class AcquireRelease(unittest.TestCase):   # ARMv8 AArch32 forms Unicorn's A32 CPU lacks: checked by the A64 they become
    def first(self, w): return struct.unpack_from('<I', D.translate([w]).code, 0)[0]

    def test_forms(self):
        self.assertEqual(self.first(asm('arm_LDA', d=2, n=1)), 0x88DFFC00 | 1 << 5 | 2)          # ldar w2, [x1]
        self.assertEqual(self.first(asm('arm_LDAB', d=2, n=1)), 0x08DFFC00 | 1 << 5 | 2)
        self.assertEqual(self.first(asm('arm_LDAH', d=2, n=1)), 0x48DFFC00 | 1 << 5 | 2)
        self.assertEqual(self.first(asm('arm_STL', t=2, n=1)), 0x889FFC00 | 1 << 5 | 2)          # stlr w2, [x1]
        self.assertEqual(self.first(asm('arm_STLB', t=2, n=1)), 0x089FFC00 | 1 << 5 | 2)
        self.assertEqual(self.first(asm('arm_STLH', m=2, n=1)), 0x489FFC00 | 1 << 5 | 2)
        self.assertEqual(self.first(asm('arm_LDAEX', d=2, n=1)), 0x885FFC00 | 1 << 5 | 2)        # ldaxr w2, [x1]
        self.assertEqual(self.first(asm('arm_STLEX', d=3, t=2, n=1)), 0x8800FC00 | 17 << 16 | 1 << 5 | 2)   # stlxr w17, w2, [x1]


if __name__ == '__main__':
    unittest.main()


@unittest.skipIf(D.U is None, 'Unicorn is not installed (PC test bench only)')
class MiscTail(unittest.TestCase):
    setUpClass = classmethod(lambda cls: setattr(cls, 'r', D.Runner()))
    check = Misc.check

    def test_pack_and_extend16(self):
        for rr in range(4): self.check([asm('arm_UXTB16', d=2, m=3, r=rr)])
        for imm in (0, 1, 8, 16, 31):
            self.check([asm('arm_PKHBT', d=2, n=4, m=3, v=imm)])
            self.check([asm('arm_PKHTB', d=2, n=4, m=3, v=imm)])

    def test_parallel_saturating_and_halving(self):
        for kind in ('Q', 'UQ', 'SH', 'UH'):
            for op in ('ADD8', 'ADD16', 'SUB8', 'SUB16'):
                with self.subTest(kind + op):
                    self.check([asm(f'arm_{kind}{op}', d=2, n=4, m=3)])
                    self.check([asm(f'arm_{kind}{op}', d=4, n=4, m=4)])

    def test_crc32(self):
        for name in ('arm_CRC32', 'arm_CRC32C'):
            for z in range(3): self.check([asm(name, z=z, d=2, n=4, m=3)])

    def test_unprivileged_loads_stores(self):   # user mode: LDRT/STRT and friends are the post-indexed forms
        def pointed(st, rng):
            regs = list(st.regs); regs[1] = D.DATA + 0x400 + 2 * rng.randrange(0x400); regs[2] = 2 * rng.randrange(16)
            return st._replace(regs=tuple(regs))
        rng = random.Random(4)
        for name, base in (('LDRH', 'arm_LDRH_imm'), ('STRH', 'arm_STRH_imm'), ('LDRSB', 'arm_LDRSB_imm'), ('LDRSH', 'arm_LDRSH_imm'),
                           ('LDRH_reg', 'arm_LDRH_reg'), ('LDR_reg', 'arm_LDR_reg'), ('STRB_reg', 'arm_STRB_reg')):
            word = asm(base, p=0, u=1, w=0, n=1, t=0, v=6, m=2) | 1 << 21
            with self.subTest(name, word=hex(word)):
                for k in range(10):
                    st = pointed(D.random_state(rng, mem=True), rng)
                    want, got = D.same(self.r, [word], st)
                    self.assertEqual(got, want)
