"""The a32 translator's VFP (scalar floating point) instructions, differential against Unicorn's A32: d0-d31 and FPSCR
(NZCV and mode bits) compared after each run, from random states holding NaNs, signed zeros, denormals and infinities,
under random FPSCR modes (FZ, DN, rounding). Registers are random per run, aliasing included. PC test bench only."""
import random
import unittest

import a32_diff as D
from a32_diff import asm

RUNS = 25


def reg(r, dbl):
    """(4-bit field, extra bit) of an S or D register number, in the A32 encoding's split"""
    return (r & 15, r >> 4) if dbl else (r >> 1, r & 1)


def v3(name, z, d, n=0, m=0, dz=None, mz=None, **kw):
    """a VFP word from register numbers; dz/mz give d's and m's size where it differs from z"""
    dd, DD = reg(d, z if dz is None else dz)
    nn, NN = reg(n, z)
    mm, MM = reg(m, z if mz is None else mz)
    return asm(name, z=z, d=dd, D=DD, n=nn, N=NN, m=mm, M=MM, **kw)


def vfp_state(rng, mem=False):
    st = D.random_state(rng, mem=mem)
    return st._replace(d=D.random_fp(rng), fpscr=rng.choice(D.FPSCR_MODES) | rng.getrandbits(4) << 28)


@unittest.skipIf(D.U is None, 'Unicorn is not installed (PC test bench only)')
class Vfp(unittest.TestCase):
    @classmethod
    def setUpClass(cls): cls.r = D.Runner()

    def check(self, make, runs=RUNS, seed=5, mem=False, fix=None):
        """make(rng) -> list of words; fix(st, rng) -> st adjusts the state (pointers, operand ranges)"""
        rng = random.Random(seed)
        for k in range(runs):
            words = make(rng)
            st = vfp_state(rng, mem)
            if fix: st = fix(st, rng)
            want, got = D.same(self.r, words, st)
            self.assertEqual(got, want, f'run {k}: words {[hex(w) for w in words]} fpscr {st.fpscr:#x}')

    def test_arithmetic(self):
        for name in ('VADD', 'VSUB', 'VMUL', 'VDIV', 'VNMUL', 'VMLA', 'VMLS', 'VNMLA', 'VNMLS', 'VFMA', 'VFMS',
                     'VFNMA', 'VFNMS', 'VMAXNM', 'VMINNM'):
            for z in (0, 1):
                with self.subTest(name, z=z):
                    self.check(lambda rng: [v3(f'vfp_{name}', z, rng.randrange(32), rng.randrange(32), rng.randrange(32))])

    def test_vsel(self):
        for cc in range(4):
            for z in (0, 1):
                with self.subTest(cc=cc, z=z):
                    self.check(lambda rng: [v3('vfp_VSEL', z, rng.randrange(32), rng.randrange(32), rng.randrange(32), c=cc)])

    def test_unary(self):
        for name in ('VMOV_reg', 'VABS', 'VNEG', 'VSQRT'):
            for z in (0, 1):
                with self.subTest(name, z=z):
                    self.check(lambda rng: [v3(f'vfp_{name}', z, rng.randrange(32), m=rng.randrange(32))])

    def test_compare(self):
        for e in (0, 1):
            for z in (0, 1):
                with self.subTest(e=e, z=z):
                    self.check(lambda rng: [v3('vfp_VCMP', z, rng.randrange(32), m=rng.randrange(32), E=e)])
                    self.check(lambda rng: [v3('vfp_VCMP_zero', z, rng.randrange(32), E=e)])

    def test_compare_then_flags(self):   # vcmp; vmrs APSR_nzcv, fpscr; then a conditional move reads them
        for z in (0, 1):
            with self.subTest(z=z):
                self.check(lambda rng: [v3('vfp_VCMP', z, rng.randrange(32), m=rng.randrange(32)), asm('vfp_VMRS', t=15),
                                        D.dp_imm('mov', 0, 0, 0, 0, 1, c=rng.choice(list(D.CONDS)))])

    def test_converts(self):
        for z in (0, 1):
            for s in (0, 1):
                with self.subTest('from_int', z=z, s=s):
                    self.check(lambda rng: [v3('vfp_VCVT_from_int', z, rng.randrange(32), m=rng.randrange(32), mz=0, s=s)])
            for r in (0, 1):
                for name in ('VCVT_to_s32', 'VCVT_to_u32'):
                    with self.subTest(name, z=z, r=r):
                        self.check(lambda rng: [v3(f'vfp_{name}', z, rng.randrange(32), m=rng.randrange(32), dz=0, r=r)])
            with self.subTest('f_to_f', z=z):
                self.check(lambda rng: [v3('vfp_VCVT_f_to_f', z, rng.randrange(32), m=rng.randrange(32), dz=1 - z)])

    def test_vmov_imm(self):
        for z in (0, 1):
            with self.subTest(z=z):
                self.check(lambda rng: [v3('vfp_VMOV_imm', z, rng.randrange(32), v=rng.randrange(256))])

    def test_core_register_moves(self):
        cases = {
            'u32_f32': lambda rng: [asm('vfp_VMOV_u32_f32', n=(s := rng.randrange(32)) >> 1, N=s & 1, t=rng.randrange(15))],
            'f32_u32': lambda rng: [asm('vfp_VMOV_f32_u32', n=(s := rng.randrange(32)) >> 1, N=s & 1, t=rng.randrange(15))],
            'u32_f64': lambda rng: [asm('vfp_VMOV_u32_f64', d=(r := rng.randrange(32)) & 15, D=r >> 4, t=rng.randrange(15))],
            'f64_u32': lambda rng: [asm('vfp_VMOV_f64_u32', n=(r := rng.randrange(32)) & 15, N=r >> 4, t=rng.randrange(15))],
            'from_i32': lambda rng: [asm('vfp_VMOV_from_i32', n=(r := rng.randrange(32)) & 15, N=r >> 4, i=rng.randrange(2), t=rng.randrange(15))],
            'to_i32': lambda rng: [asm('vfp_VMOV_to_i32', n=(r := rng.randrange(32)) & 15, N=r >> 4, i=rng.randrange(2), t=rng.randrange(15))],
            '2u32_f64': lambda rng: [asm('vfp_VMOV_2u32_f64', m=(r := rng.randrange(32)) & 15, M=r >> 4, t=rng.randrange(15), u=rng.randrange(15))],
            'f64_2u32': lambda rng: [asm('vfp_VMOV_f64_2u32', m=(r := rng.randrange(32)) & 15, M=r >> 4, t=(t := rng.randrange(15)), u=(t + 1 + rng.randrange(14)) % 15)],
            '2u32_2f32': lambda rng: [asm('vfp_VMOV_2u32_2f32', m=(s := rng.randrange(31)) >> 1, M=s & 1, t=rng.randrange(15), u=rng.randrange(15))],
            '2f32_2u32': lambda rng: [asm('vfp_VMOV_2f32_2u32', m=(s := rng.randrange(31)) >> 1, M=s & 1, t=(t := rng.randrange(15)), u=(t + 1 + rng.randrange(14)) % 15)],
        }
        for name, make in cases.items():
            with self.subTest(name):
                self.check(make)

    def test_vmrs_vmsr(self):
        def fix(st, rng):   # the value vmsr writes: flags and mode bits only (no vector length, no trap enables)
            regs = list(st.regs); regs[3] = rng.getrandbits(4) << 28 | rng.choice(D.FPSCR_MODES)
            return st._replace(regs=tuple(regs))
        self.check(lambda rng: [asm('vfp_VMSR', t=3)], fix=fix)
        self.check(lambda rng: [asm('vfp_VMRS', t=rng.randrange(15))])
        self.check(lambda rng: [asm('vfp_VMSR', t=3), v3('vfp_VADD', 0, 0, 1, 2)], fix=fix)   # the new mode reaches the next op
        self.check(lambda rng: [asm('vfp_VMSR', t=3), asm('vfp_VMRS', t=4)], fix=fix)            # round trip (no flags raised between)

    def pointed(self, st, rng, base=1):
        regs = list(st.regs); regs[base] = D.DATA + 0x400 + 4 * rng.randrange(0x800)
        return st._replace(regs=tuple(regs))

    def test_vldr_vstr(self):
        for name in ('VLDR', 'VSTR'):
            for z in (0, 1):
                with self.subTest(name, z=z):
                    def make(rng, z=z, name=name):
                        r = rng.randrange(32)
                        return [asm(f'vfp_{name}', z=z, d=reg(r, z)[0], D=reg(r, z)[1], n=1, U=rng.randrange(2), v=rng.randrange(256))]
                    self.check(make,
                               mem=True, fix=self.pointed)

    def test_vldr_literal(self):
        # vldr d3, [pc] (= the literal two words on); b over the literal; the literal
        words = [asm('vfp_VLDR', z=1, d=3, D=0, n=15, U=1, v=0), asm('arm_B', v=1), 0x89ABCDEF, 0x01234567]
        self.check(lambda rng: words, runs=3)

    def test_vpush_vpop(self):
        for z in (0, 1):
            for name in ('VPUSH', 'VPOP'):
                with self.subTest(name, z=z):
                    def make(rng, z=z, name=name):
                        n = rng.randrange(1, 9)
                        r = rng.randrange(32 - n + 1)
                        return [asm(f'vfp_{name}', z=z, d=reg(r, z)[0], D=reg(r, z)[1], v=n * (2 if z else 1))]
                    self.check(make, mem=True, fix=lambda st, rng: self.pointed(st, rng, base=13))

    def test_vldm_vstm(self):
        for name in ('VLDM_a1', 'VLDM_a2', 'VSTM_a1', 'VSTM_a2'):
            z = name.endswith('a1')
            for p, u, w in ((0, 1, 0), (0, 1, 1), (1, 0, 1)):
                with self.subTest(name, p=p, u=u, w=w):
                    def make(rng, z=z, name=name, p=p, u=u, w=w):
                        n = rng.randrange(1, 9)
                        r = rng.randrange(32 - n + 1)
                        return [asm(f'vfp_{name}', p=p, u=u, w=w, n=1, d=reg(r, z)[0], D=reg(r, z)[1], v=n * (2 if z else 1))]
                    self.check(make, mem=True, fix=self.pointed)


if __name__ == '__main__':
    unittest.main()
