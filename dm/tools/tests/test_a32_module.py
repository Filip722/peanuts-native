"""a32 module translation: guest addresses relocatable by a base the loader picks, and the fixture program (fib, both
jump-table forms, setjmp/longjmp through lr, a call through a data pointer) translated as a module and run in Unicorn's
ARM64, following LOOKUP exits through the module's table as plan 2's host will, against the same image run in Unicorn's
ARM. PC test bench for the runs (Unicorn); the relocation test is standard library only."""
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import a32_diff as D   # noqa: E402
from a32_diff import asm   # noqa: E402
from a32.ctx import Exit   # noqa: E402
from a32 import ctx as C   # noqa: E402
from a32.translate import translate_block, LATER   # noqa: E402
from a32 import a64 as A   # noqa: E402
from a32.module import translate_module, rebase, A32_FORMAT, EXIT_QUAD, JUMP_QUAD   # noqa: E402
from a32_prog import MAGIC_LR, reference   # noqa: E402
from test_a32_discover import build_prog   # noqa: E402

GBASE = 0x00100000      # where the tests load the module (guest = host address, identity)
STACK = 0x00800000
HOST = 0x04000000
TABLE = 0x06000000
CTX = 0x07000000
STUB = 0x07100000


class Relocation(unittest.TestCase):
    WORDS = [asm('arm_BL', v=0x40), asm('arm_LDR_lit', u=1, t=0, v=8), asm('arm_ADD_reg', d=1, n=15, m=2),
             asm('arm_SVC', v=7), asm('arm_B', v=0x100), asm('arm_BLX_imm', v=3), asm('arm_STR_imm', p=1, u=1, n=1, t=15, v=0),
             asm('arm_LDM', n=13, w=1, x=1 << 15), asm('arm_BKPT', v=1), 0xF7F0A0F0]

    def test_translation_at_base_plus_delta_equals_rebased(self):
        for delta in (0x1000, 0x7654000, 0x80000000):
            with self.subTest(delta=hex(delta)):
                lo = translate_block(self.WORDS, 0x2000, 0x10000, 0x10, lambda g: None)
                hi = translate_block(self.WORDS, 0x2000 + delta, 0x10000, 0x10, lambda g: None)
                self.assertTrue(lo.relocs)
                code = bytearray(lo.code)
                rebase(code, lo.relocs, delta)
                self.assertEqual(bytes(code), hi.code)

    def test_later_targets_are_left_for_the_module(self):
        blk = translate_block([asm('arm_BL', v=0x40)], 0x2000, 0x10000, 0x10, lambda g: LATER)
        self.assertEqual([t for _, t in blk.far], [0x2000 + 8 + 0x100, 0x2004])   # the call, then the fall-through


@unittest.skipIf(D.U is None, 'Unicorn is not installed (PC test bench only)')
class ModuleRun(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.img, cls.mod, cls.text, cls.L = build_prog()
        cls.tr = translate_module(cls.img, [cls.text], cls.mod)
        cls.relative = [r.offset for r in cls.mod.relocs if r.type == 23]

    def loaded_image(self):
        img = bytearray(self.img)
        for off in self.relative: struct.pack_into('<I', img, off, struct.unpack_from('<I', img, off)[0] + GBASE)
        return bytes(img) + bytes(-len(img) % 0x1000 + 0x1000)

    def run_a32(self, n):
        U, UA = D.U, D.UA
        u = U.Uc(U.UC_ARCH_ARM, U.UC_MODE_ARM)
        img = self.loaded_image()
        u.mem_map(GBASE, len(img)); u.mem_write(GBASE, img)
        u.mem_map(STACK, 0x10000)
        u.reg_write(UA.UC_ARM_REG_CPSR, 0x10)
        u.reg_write(UA.UC_ARM_REG_R0, n)
        u.reg_write(UA.UC_ARM_REG_SP, STACK + 0x10000)
        u.reg_write(UA.UC_ARM_REG_LR, MAGIC_LR)
        u.emu_start(GBASE + self.L['main'], MAGIC_LR, count=200000)
        return u.reg_read(UA.UC_ARM_REG_R0)

    def run_a64(self, n):
        U, U64 = D.U, D.U64
        tr = self.tr
        u = U.Uc(U.UC_ARCH_ARM64, U.UC_MODE_ARM)
        img = self.loaded_image()
        u.mem_map(GBASE, len(img)); u.mem_write(GBASE, img)
        u.mem_map(STACK, 0x10000)
        code = bytearray(tr.code)
        rebase(code, tr.relocs, GBASE)
        struct.pack_into('<Q', code, EXIT_QUAD, STUB)   # the loader points the veneers at the host's stubs
        struct.pack_into('<Q', code, JUMP_QUAD, STUB + 0x100)
        u.mem_map(HOST, len(code) + (-len(code) % 0x1000)); u.mem_write(HOST, bytes(code))
        table = struct.unpack(f'<{len(tr.table) // 4}I', tr.table)
        u.mem_map(CTX, 0x1000); u.mem_map(STUB, 0x1000); u.mem_map(TABLE, 0x1000)
        u.mem_write(STUB, struct.pack('<I', 0xD4200000 | 0xA32 << 5))
        jump = [A.str_imm(15, 28, C.NEXT_PC), A.movz(16, int(Exit.LOOKUP)), A.str_imm(16, 28, C.EXIT_REASON), A.b(STUB + 0x10C, STUB)]   # the host's jump stub, its lookup left to the test
        u.mem_write(STUB + 0x100, struct.pack('<4I', *jump))
        u.reg_write(U64.UC_ARM64_REG_X0, n)
        u.reg_write(U64.UC_ARM64_REG_X13, STACK + 0x10000)
        u.reg_write(U64.UC_ARM64_REG_X14, MAGIC_LR)
        u.reg_write(U64.UC_ARM64_REG_X28, CTX)
        u.reg_write(U64.UC_ARM64_REG_X26, GBASE + tr.code_lo)
        u.reg_write(U64.UC_ARM64_REG_X27, TABLE)

        def host(guest):
            off = table[(guest - GBASE - tr.code_lo) // 4]
            self.assertTrue(off, f'no translation for {guest - GBASE:#x}')
            return HOST + off

        pc, exits = host(GBASE + self.L['main']), 0
        while True:
            u.emu_start(pc, STUB, count=200000)
            reason, arg, nxt = struct.unpack('<III', bytes(u.mem_read(CTX + C.EXIT_REASON, 12)))
            self.assertEqual(reason, Exit.LOOKUP, f'exit {reason} at {nxt - GBASE:#x}')
            if nxt == MAGIC_LR: break
            pc, exits = host(nxt), exits + 1
        return u.reg_read(U64.UC_ARM64_REG_X0) & 0xFFFFFFFF, exits

    def test_program_matches_a32_and_reference(self):
        for n in range(0, 9):
            with self.subTest(n=n):
                want = self.run_a32(n)
                self.assertEqual(want, reference(n))
                got, exits = self.run_a64(n)
                self.assertEqual(got, want)
                self.assertGreater(exits, 0)

    def test_coverage_and_no_misses(self):
        self.assertEqual(self.tr.misses, [])
        translated = sum(1 for e in struct.unpack(f'<{len(self.tr.table) // 4}I', self.tr.table) if e)
        self.assertGreaterEqual(translated, len(self.tr.report.reached))   # and the words it did not reach that decode (Leftovers)
        self.assertAlmostEqual(self.tr.coverage, translated / (self.text[1] // 4))   # text words, padding included

    def test_format(self):
        self.assertEqual(A32_FORMAT, 2)
        self.assertEqual(len(self.tr.table) % 4, 0)


if __name__ == '__main__':
    unittest.main()


class Leftovers(unittest.TestCase):
    def test_code_the_walk_missed_is_translated(self):
        """code behind a jump discovery cannot bound (the audio renderer's sort in Pikmin 3 Deluxe's sdk, whose cmp is on another path) has a
        translation all the same; a word no pattern takes has none"""
        import nso
        import a32_fixture as fx
        raw, _ = fx.module([0xE12FFF11, 0xE3A00005, 0xE12FFF1E, 0xF7F7F7F7], symbols=[('f', fx.CODE, True)])   # bx r1; mov r0, #5; bx lr; not an instruction
        m = nso.load(raw, 'fixture')
        tr = translate_module(bytes(m.image), m.segments)
        at = [struct.unpack_from('<I', tr.table, fx.CODE - tr.code_lo + 4 * i)[0] for i in range(4)]
        self.assertTrue(at[0] and at[1] and at[2], at)
        self.assertEqual(at[3], 0)
        self.assertNotIn(fx.CODE + 4, tr.report.reached)   # the walk's own report stays what it found
        self.assertEqual(tr.misses, [])


class ImageFile(unittest.TestCase):
    def test_write_image_header_and_bytes(self):
        import struct, tempfile, os
        from a32.module import write_image, IMAGE_MAGIC, A32_FORMAT
        import nso
        import a32_fixture as fx
        raw, _ = fx.module([0xE12FFF1E], symbols=[('f', fx.CODE, True)], data_words=[1, 2, 3])
        m = nso.load(raw, 'fixture')
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, 'x.a32image')
            write_image(m, p)
            b = open(p, 'rb').read()
        self.assertEqual(b[:4], IMAGE_MAGIC)
        fmt, size, bss = struct.unpack_from('<III', b, 4)
        self.assertEqual((fmt, size, bss), (A32_FORMAT, len(m.image), m.bss))
        self.assertEqual(struct.unpack_from('<6I', b, 16), tuple(x for s in m.segments for x in s))
        self.assertEqual(b[40:72], m.build_id)
        self.assertEqual(b[72:], bytes(m.image))
