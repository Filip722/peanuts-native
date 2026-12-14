"""The AArch64 encoders of the a32 translator (dm/tools/a32/a64.py), checked against Capstone's AArch64 disassembly.
Skipped without Capstone (the PC test bench has it: see dm/tools/a32/README.md)."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from a32 import a64 as A   # noqa: E402

try:
    import capstone
    CS = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
except ImportError:
    CS = None


def text(word, pc=0):
    i = list(CS.disasm(word.to_bytes(4, 'little'), pc))
    return f'{i[0].mnemonic} {i[0].op_str}'.strip() if i else None


CASES = [
    (A.add_reg(0, 1, 2), 'add w0, w1, w2'),
    (A.adds_reg(0, 1, 2, 'lsl', 3), 'adds w0, w1, w2, lsl #3'),
    (A.sub_reg(3, 4, 5, 'asr', 31), 'sub w3, w4, w5, asr #31'),
    (A.subs_reg(31, 1, 2), 'cmp w1, w2'),
    (A.add_imm(0, 1, 0xFFF), 'add w0, w1, #0xfff'),
    (A.add_imm(0, 1, 1, shift12=True), 'add w0, w1, #1, lsl #12'),
    (A.subs_imm(31, 1, 5), 'cmp w1, #5'),
    (A.add_imm(28, 28, 8, sf=1), 'add x28, x28, #8'),
    (A.adc(0, 1, 2), 'adc w0, w1, w2'),
    (A.adcs(0, 1, 2), 'adcs w0, w1, w2'),
    (A.sbc(0, 1, 2), 'sbc w0, w1, w2'),
    (A.sbcs(0, 1, 2), 'sbcs w0, w1, w2'),
    (A.and_reg(0, 1, 2, 'ror', 4), 'and w0, w1, w2, ror #4'),
    (A.ands_reg(0, 1, 2), 'ands w0, w1, w2'),
    (A.orr_reg(0, 1, 2), 'orr w0, w1, w2'),
    (A.mov_reg(5, 6), 'mov w5, w6'),
    (A.mov_reg(5, 6, sf=1), 'mov x5, x6'),
    (A.eor_reg(0, 1, 2, 'lsr', 1), 'eor w0, w1, w2, lsr #1'),
    (A.bic_reg(0, 1, 2), 'bic w0, w1, w2'),
    (A.bics_reg(0, 1, 2), 'bics w0, w1, w2'),
    (A.orn_reg(0, 31, 2), 'mvn w0, w2'),
    (A.movz(15, 0x1234, 16), 'mov w15, #0x12340000'),
    (A.movk(15, 0xABCD, 0), 'movk w15, #0xabcd'),
    (A.movz(16, 0x10, 0, sf=1), 'mov x16, #0x10'),
    (A.lslv(0, 1, 2), 'lsl w0, w1, w2'),
    (A.lsrv(0, 1, 2), 'lsr w0, w1, w2'),
    (A.asrv(0, 1, 2), 'asr w0, w1, w2'),
    (A.rorv(0, 1, 2), 'ror w0, w1, w2'),
    (A.madd(0, 1, 2, 3), 'madd w0, w1, w2, w3'),
    (A.madd(0, 1, 2, 31), 'mul w0, w1, w2'),
    (A.msub(0, 1, 2, 3), 'msub w0, w1, w2, w3'),
    (A.umaddl(0, 1, 2, 31), 'umull x0, w1, w2'),
    (A.smaddl(0, 1, 2, 3), 'smaddl x0, w1, w2, x3'),
    (A.clz(0, 1), 'clz w0, w1'),
    (A.rbit(0, 1), 'rbit w0, w1'),
    (A.rev(0, 1), 'rev w0, w1'),
    (A.rev16(0, 1), 'rev16 w0, w1'),
    (A.ubfm(0, 1, 4, 11), 'ubfx w0, w1, #4, #8'),
    (A.sbfm(0, 1, 0, 7), 'sxtb w0, w1'),
    (A.bfm(0, 1, 28, 3), 'bfi w0, w1, #4, #4'),
    (A.extr(0, 1, 1, 8), 'ror w0, w1, #8'),
    (A.csel(0, 1, 2, 'ne'), 'csel w0, w1, w2, ne'),
    (A.csinc(0, 31, 31, 'eq'), 'cset w0, ne'),
    (A.ccmp_imm(1, 0, 0b0100, 'ne'), 'ccmp w1, #0, #4, ne'),
    (A.mrs_nzcv(15), 'mrs x15, nzcv'),
    (A.msr_nzcv(15), 'msr nzcv, x15'),
    (A.ldr_imm(0, 1, 8), 'ldr w0, [x1, #8]'),
    (A.ldr_imm(0, 28, 16, sf=1), 'ldr x0, [x28, #0x10]'),
    (A.str_imm(0, 28, 0x40), 'str w0, [x28, #0x40]'),
    (A.ldrb_imm(0, 1, 3), 'ldrb w0, [x1, #3]'),
    (A.ldrh_imm(0, 1, 2), 'ldrh w0, [x1, #2]'),
    (A.ldrsb_imm(0, 1, 0), 'ldrsb w0, [x1]'),
    (A.ldrsh_imm(0, 1, 0), 'ldrsh w0, [x1]'),
    (A.strb_imm(0, 1, 0), 'strb w0, [x1]'),
    (A.strh_imm(0, 1, 0), 'strh w0, [x1]'),
    (A.ldr_reg_uxtw(0, 25, 1), 'ldr w0, [x25, w1, uxtw]'),
    (A.ldr_reg(0, 27, 15, sf=0, shift=False), 'ldr w0, [x27, x15]'),
    (A.ldxr(0, 1), 'ldxr w0, [x1]'),
    (A.stxr(2, 0, 1), 'stxr w2, w0, [x1]'),
    (A.ldxrb(0, 1), 'ldxrb w0, [x1]'),
    (A.stxrh(2, 0, 1), 'stxrh w2, w0, [x1]'),
    (A.ldxp(0, 1, 2), 'ldxp w0, w1, [x2]'),
    (A.stxp(3, 0, 1, 2), 'stxp w3, w0, w1, [x2]'),
    (A.dmb('ish'), 'dmb ish'),
    (A.dsb('sy'), 'dsb sy'),
    (A.isb(), 'isb'),
    (A.clrex(), 'clrex'),
    (A.brk(0xA32), 'brk #0xa32'),
    (A.br(16), 'br x16'),
    (A.blr(16), 'blr x16'),
    (A.nop(), 'nop'),
    (A.sdiv(0, 1, 2), 'sdiv w0, w1, w2'),
    (A.udiv(0, 1, 2), 'udiv w0, w1, w2'),
    (A.smsubl(0, 1, 2, 3), 'smsubl x0, w1, w2, x3'),
    (A.ldar(2, 1), 'ldar w2, [x1]'),
    (A.ldarb(2, 1), 'ldarb w2, [x1]'),
    (A.ldarh(2, 1), 'ldarh w2, [x1]'),
    (A.stlr(2, 1), 'stlr w2, [x1]'),
    (A.stlrb(2, 1), 'stlrb w2, [x1]'),
    (A.stlrh(2, 1), 'stlrh w2, [x1]'),
    (A.ldaxr(2, 1), 'ldaxr w2, [x1]'),
    (A.ldaxrb(2, 1), 'ldaxrb w2, [x1]'),
    (A.ldaxrh(2, 1), 'ldaxrh w2, [x1]'),
    (A.ldaxp(2, 3, 1), 'ldaxp w2, w3, [x1]'),
    (A.stlxr(17, 2, 1), 'stlxr w17, w2, [x1]'),
    (A.stlxrb(17, 2, 1), 'stlxrb w17, w2, [x1]'),
    (A.stlxrh(17, 2, 1), 'stlxrh w17, w2, [x1]'),
    (A.stlxp(17, 2, 3, 1), 'stlxp w17, w2, w3, [x1]'),
    (A.fldst('ldr', 's', 16, 28, 0x104), 'ldr s16, [x28, #0x104]'),
    (A.fldst('str', 'd', 17, 28, 0x1F8), 'str d17, [x28, #0x1f8]'),
    (A.fldst('ldr', 'q', 18, 28, 0x110), 'ldr q18, [x28, #0x110]'),
    (A.fldst('str', 'q', 18, 16, 0), 'str q18, [x16]'),
    (A.fp2('fadd', 0, 16, 17, 18), 'fadd s16, s17, s18'),
    (A.fp2('fsub', 1, 16, 17, 18), 'fsub d16, d17, d18'),
    (A.fp2('fmul', 0, 16, 17, 18), 'fmul s16, s17, s18'),
    (A.fp2('fdiv', 1, 16, 17, 18), 'fdiv d16, d17, d18'),
    (A.fp2('fnmul', 0, 16, 17, 18), 'fnmul s16, s17, s18'),
    (A.fp2('fmaxnm', 1, 16, 17, 18), 'fmaxnm d16, d17, d18'),
    (A.fp2('fminnm', 0, 16, 17, 18), 'fminnm s16, s17, s18'),
    (A.fp1('fneg', 0, 16, 17), 'fneg s16, s17'),
    (A.fp1('fabs', 1, 16, 17), 'fabs d16, d17'),
    (A.fp1('fsqrt', 0, 16, 17), 'fsqrt s16, s17'),
    (A.fp1('fcvt_d', 0, 16, 17), 'fcvt d16, s17'),
    (A.fp1('fcvt_s', 1, 16, 17), 'fcvt s16, d17'),
    (A.fp1('frinti', 1, 16, 17), 'frinti d16, d17'),
    (A.fp1('frintx', 0, 16, 17), 'frintx s16, s17'),
    (A.fp1('frintz', 0, 16, 17), 'frintz s16, s17'),
    (A.fp1('frintn', 0, 16, 17), 'frintn s16, s17'),
    (A.fp1('frinta', 0, 16, 17), 'frinta s16, s17'),
    (A.fp1('frintp', 0, 16, 17), 'frintp s16, s17'),
    (A.fp1('frintm', 0, 16, 17), 'frintm s16, s17'),
    (A.fp3('fmadd', 0, 16, 17, 18, 19), 'fmadd s16, s17, s18, s19'),
    (A.fp3('fmsub', 1, 16, 17, 18, 19), 'fmsub d16, d17, d18, d19'),
    (A.fp3('fnmadd', 0, 16, 17, 18, 19), 'fnmadd s16, s17, s18, s19'),
    (A.fp3('fnmsub', 1, 16, 17, 18, 19), 'fnmsub d16, d17, d18, d19'),
    (A.fcmp(0, 16, 17), 'fcmp s16, s17'),
    (A.fcmp(1, 16, None), 'fcmp d16, #0.0'),
    (A.fcsel(0, 16, 17, 18, 'ge'), 'fcsel s16, s17, s18, ge'),
    (A.cvtf(True, 0, 16, 17), 'scvtf s16, w17'),
    (A.cvtf(False, 1, 16, 17), 'ucvtf d16, w17'),
    (A.fcvtz(True, 0, 17, 16), 'fcvtzs w17, s16'),
    (A.fcvtz(False, 1, 17, 16), 'fcvtzu w17, d16'),
    (A.mrs_fpcr(16), 'mrs x16, fpcr'),
    (A.msr_fpcr(16), 'msr fpcr, x16'),
    (A.vlogic('and', 1, 16, 17, 18), 'and v16.16b, v17.16b, v18.16b'),
    (A.vlogic('bic', 0, 16, 17, 18), 'bic v16.8b, v17.8b, v18.8b'),
    (A.vlogic('orr', 1, 16, 17, 18), 'orr v16.16b, v17.16b, v18.16b'),
    (A.vlogic('orn', 0, 16, 17, 18), 'orn v16.8b, v17.8b, v18.8b'),
    (A.vlogic('eor', 1, 16, 17, 18), 'eor v16.16b, v17.16b, v18.16b'),
    (A.vlogic('bsl', 0, 16, 17, 18), 'bsl v16.8b, v17.8b, v18.8b'),
    (A.vlogic('bit', 1, 16, 17, 18), 'bit v16.16b, v17.16b, v18.16b'),
    (A.vlogic('bif', 0, 16, 17, 18), 'bif v16.8b, v17.8b, v18.8b'),
    (A.vnot(1, 16, 17), 'mvn v16.16b, v17.16b'),
    (A.vperm('zip1', 1, 2, 16, 17, 18), 'zip1 v16.4s, v17.4s, v18.4s'),
    (A.vperm('zip2', 0, 0, 16, 17, 18), 'zip2 v16.8b, v17.8b, v18.8b'),
    (A.vperm('uzp1', 1, 1, 16, 17, 18), 'uzp1 v16.8h, v17.8h, v18.8h'),
    (A.vperm('uzp2', 0, 1, 16, 17, 18), 'uzp2 v16.4h, v17.4h, v18.4h'),
    (A.vperm('trn1', 1, 0, 16, 17, 18), 'trn1 v16.16b, v17.16b, v18.16b'),
    (A.vperm('trn2', 0, 2, 16, 17, 18), 'trn2 v16.2s, v17.2s, v18.2s'),
    (A.vext(1, 16, 17, 18, 3), 'ext v16.16b, v17.16b, v18.16b, #3'),
    (A.vrev(32, 1, 1, 16, 17), 'rev32 v16.8h, v17.8h'),
    (A.vrev(64, 0, 2, 16, 17), 'rev64 v16.2s, v17.2s'),
    (A.vrev(16, 1, 0, 16, 17), 'rev16 v16.16b, v17.16b'),
    (A.dup_elem(0, 1, 16, 17, 2), 'dup v16.4h, v17.h[2]'),
    (A.dup_elem(1, 2, 16, 17, 1), 'dup v16.4s, v17.s[1]'),
    (A.dup_elem(1, 0, 16, 17, 7), 'dup v16.16b, v17.b[7]'),
    (A.tbl(0, 16, 20, 2, 17), 'tbl v16.8b, {v20.16b, v21.16b}, v17.8b'),
    (A.tbl(0, 16, 20, 1, 17, tbx=True), 'tbx v16.8b, {v20.16b}, v17.8b'),
    (A.movi8(0, 22, 0x18), 'movi v22.8b, #0x18'),
    (A.cmhs(0, 0, 23, 17, 22), 'cmhs v23.8b, v17.8b, v22.8b'),
]


@unittest.skipIf(CS is None, 'Capstone is not installed (PC test bench only)')
class Encoders(unittest.TestCase):
    def test_against_capstone(self):
        for word, want in CASES:
            with self.subTest(want=want): self.assertEqual(text(word), want)

    def test_branches_relative(self):
        self.assertEqual(text(A.b(0x100, 0x180), 0x100), 'b #0x180')
        self.assertEqual(text(A.bl(0x100, 0x80), 0x100), 'bl #0x80')
        self.assertEqual(text(A.b_cond('lt', 0x100, 0x200), 0x100), 'b.lt #0x200')
        self.assertEqual(text(A.cbz(3, 0x100, 0x104), 0x100), 'cbz w3, #0x104')
        self.assertEqual(text(A.cbnz(3, 0x100, 0xF0), 0x100), 'cbnz w3, #0xf0')
        self.assertEqual(text(A.tbnz(3, 31, 0x100, 0x110), 0x100), 'tbnz w3, #0x1f, #0x110')


class Ranges(unittest.TestCase):
    def test_out_of_range_immediates_raise(self):
        for call in (lambda: A.add_imm(0, 1, 0x1000), lambda: A.movz(0, 0x10000, 0), lambda: A.ldr_imm(0, 1, 2),
                     lambda: A.b(0, 1 << 28), lambda: A.b_cond('eq', 0, 1 << 21), lambda: A.add_reg(0, 1, 2, 'lsl', 32),
                     lambda: A.reg(32)):
            with self.assertRaises(ValueError): call()


if __name__ == '__main__':
    unittest.main()
