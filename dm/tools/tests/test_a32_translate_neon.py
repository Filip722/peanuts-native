"""The a32 translator's NEON (Advanced SIMD) instructions, differential against Unicorn's ARMv8 A32 CPU: d0-d31, FPSCR,
core registers and memory compared, from random states (the VFP tests' value pools). PC test bench only."""
import random
import unittest

import a32_diff as D
from a32_diff import asm
from test_a32_translate_vfp import vfp_state

RUNS = 20


def q3(name, Q, d, n=0, m=0, **kw):
    """a NEON word from D register numbers (even ones for Q forms)"""
    return asm(name, Q=Q, d=d & 15, D=d >> 4, n=n & 15, N=n >> 4, m=m & 15, M=m >> 4, **kw)


def r(rng, Q, room=1):
    """a D register number: even for Q, leaving room registers from it"""
    return rng.randrange(0, 33 - 2 * room, 2) if Q else rng.randrange(33 - room)


@unittest.skipIf(D.U is None, 'Unicorn is not installed (PC test bench only)')
class Neon(unittest.TestCase):
    @classmethod
    def setUpClass(cls): cls.r = D.Runner()

    def check(self, make, runs=RUNS, seed=9, mem=False, fix=None):
        rng = random.Random(seed)
        for k in range(runs):
            words = make(rng)
            st = vfp_state(rng, mem)
            if fix: st = fix(st, rng)
            want, got = D.same(self.r, words, st)
            self.assertEqual(got, want, f'run {k}: words {[hex(w) for w in words]}')

    def test_bitwise(self):
        for name in ('VAND_reg', 'VBIC_reg', 'VORR_reg', 'VORN_reg', 'VEOR_reg', 'VBSL', 'VBIT', 'VBIF'):
            for Q in (0, 1):
                with self.subTest(name, Q=Q):
                    self.check(lambda rng: [q3(f'asimd_{name}', Q, r(rng, Q), r(rng, Q), r(rng, Q))])

    def test_vmvn_vswp(self):
        for Q in (0, 1):
            with self.subTest(Q=Q):
                self.check(lambda rng: [q3('asimd_VMVN_reg', Q, r(rng, Q), m=r(rng, Q))])
                self.check(lambda rng: [q3('asimd_VSWP', Q, (d := r(rng, Q)), m=(d + 2 * (1 + Q) * rng.randrange(1, 4)) % 32)])

    def test_zip_uzp_trn(self):
        for name in ('VZIP', 'VUZP', 'VTRN'):
            for Q in (0, 1):
                for z in range(3):
                    if name != 'VTRN' and Q == 0 and z == 2: continue   # undefined (it is VTRN.32)
                    with self.subTest(name, Q=Q, z=z):
                        self.check(lambda rng: [q3(f'asimd_{name}', Q, (d := r(rng, Q)), m=(d + 2 * (1 + Q) * rng.randrange(1, 4)) % 32, z=z)])

    def test_vext(self):
        for Q in (0, 1):
            with self.subTest(Q=Q):
                self.check(lambda rng: [q3('asimd_VEXT', Q, r(rng, Q), r(rng, Q), r(rng, Q), i=rng.randrange(16 if Q else 8))])

    def test_vrev(self):
        for o in range(3):
            for z in range(3 - o):
                for Q in (0, 1):
                    with self.subTest(o=o, z=z, Q=Q):
                        self.check(lambda rng: [q3('asimd_VREV', Q, r(rng, Q), m=r(rng, Q), o=o, z=z)])

    def test_vdup_scalar(self):
        for Q in (0, 1):
            for imm4 in [1, 3, 5, 7, 9, 11, 13, 15, 2, 6, 10, 14, 4, 12]:
                with self.subTest(Q=Q, imm4=imm4):
                    self.check(lambda rng: [q3('asimd_VDUP_scalar', Q, r(rng, Q), m=rng.randrange(32), i=imm4)], runs=6)

    def test_vtbl_vtbx(self):
        for name in ('VTBL', 'VTBX'):
            for z in range(4):
                with self.subTest(name, len=z + 1):
                    def make(rng, name=name, z=z):
                        return [q3(f'asimd_{name}', 0, rng.randrange(32), rng.randrange(32 - z), rng.randrange(32), z=z)]

                    def fix(st, rng):   # small indexes, so both in-range and out-of-range lanes occur
                        d = list(st.d)
                        for i in range(32): d[i] = int.from_bytes(bytes(rng.randrange(40) for _ in range(8)), 'little') if rng.random() < .5 else d[i]
                        return st._replace(d=tuple(d))
                    self.check(make, fix=fix)

    def test_vmov_imm(self):
        for cmode in range(16):
            for op in (0, 1):
                if cmode == 15 and op == 1: continue
                for Q in (0, 1):
                    with self.subTest(cmode=cmode, op=op, Q=Q):
                        def make(rng, cmode=cmode, op=op, Q=Q):
                            v, d = rng.randrange(256), r(rng, Q)
                            return [asm('asimd_VMOV_imm', a=v >> 7, b=v >> 6 & 1, c=v >> 5 & 1, d=v >> 4 & 1, e=v >> 3 & 1,
                                        f=v >> 2 & 1, g=v >> 1 & 1, h=v & 1, V=d & 15, D=d >> 4, m=cmode, o=op, Q=Q)]
                        self.check(make, runs=6)

    # --- loads and stores: r1 points into the data window; post-index by r2 is small

    @staticmethod
    def pointed(st, rng):
        regs = list(st.regs)
        regs[1] = D.DATA + 0x400 + rng.randrange(0x400)
        regs[2] = rng.randrange(0x40)
        return st._replace(regs=tuple(regs))

    TYPES = {0b0111: (1, 1, 0), 0b1010: (1, 2, 0), 0b0110: (1, 3, 0), 0b0010: (1, 4, 0), 0b1000: (2, 1, 1),
             0b1001: (2, 1, 2), 0b0011: (2, 2, 2), 0b0100: (3, 1, 1), 0b0101: (3, 1, 2), 0b0000: (4, 1, 1), 0b0001: (4, 1, 2)}

    def test_vld_vst_multiple(self):
        for name in ('v8_VLD_multiple', 'v8_VST_multiple'):
            for typ, (nelem, regs, inc) in self.TYPES.items():
                for z in range(4):
                    if z == 3 and nelem > 1: continue
                    with self.subTest(name, type=typ, z=z):
                        def make(rng, name=name, typ=typ, nelem=nelem, regs=regs, inc=inc, z=z):
                            last = inc * (nelem - 1) + regs
                            d = rng.randrange(33 - last)
                            return [asm(name, D=d >> 4, d=d & 15, n=1, x=typ, z=z, a=0, m=rng.choice((15, 13, 2)))]
                        self.check(make, runs=8, mem=True, fix=self.pointed)

    def test_vld_vst_single(self):
        for name in ('v8_VLD_single', 'v8_VST_single'):
            for nelem in (1, 2, 3, 4):
                for z in range(3):
                    with self.subTest(name, nelem=nelem, z=z):
                        def make(rng, name=name, nelem=nelem, z=z):
                            inc = 1 if nelem == 1 or z == 0 else rng.choice((1, 2))
                            index = rng.randrange(8 >> z)
                            ia = index << (z + 1) | (inc - 1) << z if z else index << 1
                            d = rng.randrange(32 - inc * (nelem - 1))
                            return [asm(name, D=d >> 4, d=d & 15, n=1, z=z, N=nelem - 1, a=ia, m=rng.choice((15, 13, 2)))]
                        self.check(make, runs=8, mem=True, fix=self.pointed)

    def test_vld_all_lanes(self):
        for nelem in (1, 2, 3, 4):
            for z in range(3):
                for T in (0, 1):
                    with self.subTest(nelem=nelem, z=z, T=T):
                        def make(rng, nelem=nelem, z=z, T=T):
                            inc = T + 1
                            regs = inc if nelem == 1 else 1
                            d = rng.randrange(33 - (inc * (nelem - 1) + regs))
                            return [asm('v8_VLD_all_lanes', D=d >> 4, d=d & 15, n=1 << 2 | (nelem - 1), z=z, T=T, a=0,
                                        m=rng.choice((15, 13, 2)))]
                        self.check(make, runs=6, mem=True, fix=self.pointed)


if __name__ == '__main__':
    unittest.main()
