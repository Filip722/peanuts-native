"""The 32-bit svc ABI table (a32/svcabi.py) against svc wrappers: written by hand here."""
import os, struct, sys, unittest
sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..'))
from a32 import svcabi   # noqa: E402

# a GetInfo wrapper of the ABI's shape, written by hand: the result pointer saved on the stack, r0 and r3 from the caller's stack, r1 and r2 stored after the svc
GETINFO = [0xE92D0011, 0xE59D0008, 0xE59D300C, 0xEF000029, 0xE59D4000, 0xE5841000, 0xE5842004, 0xE8BD0011, 0xE12FFF1E]
# SleepThread: a bare svc
SLEEP = [0xEF00000B, 0xE12FFF1E]


def img(words): return b''.join(struct.pack('<I', w) for w in words)


class Wrappers(unittest.TestCase):
    def test_finds_wrappers(self):
        ws = svcabi.wrappers(img(SLEEP + GETINFO), 0, 4 * len(SLEEP + GETINFO))
        self.assertEqual([w.num for w in ws], [0x0B, 0x29])

    def test_getinfo_shape(self):
        w = svcabi.wrappers(img(GETINFO), 0, 4 * len(GETINFO))[0]
        self.assertEqual(w.outs, [1, 2])                 # r1 and r2 stored after the svc
        self.assertEqual(w.stack_pairs, [(0, 3)])        # r0, r3 loaded from adjacent stack words: one 64-bit argument

    def test_table_matches_wrapper(self):
        w = svcabi.wrappers(img(GETINFO), 0, 4 * len(GETINFO))[0]
        self.assertEqual(svcabi.check(w), [])

    def test_check_catches_wrong_row(self):
        w = svcabi.wrappers(img(GETINFO), 0, 4 * len(GETINFO))[0]
        bad = svcabi.Row(0x29, 'GetInfo', ins={1: (1, None), 2: (2, None), 3: (3, 0)}, outs={0: (0, None), 1: (1, None)})
        self.assertNotEqual(svcabi.check(w, bad), [])

    def test_every_row_is_well_formed(self):
        for num, row in svcabi.TABLE.items():
            regs = [r for lo_hi in row.ins.values() for r in lo_hi if r is not None]
            self.assertEqual(len(regs), len(set(regs)), hex(num))    # no 32-bit register feeds two inputs
            self.assertTrue(all(0 <= r <= 7 for r in regs), hex(num))

    def test_header_is_current(self):
        path = os.path.join(os.path.dirname(__file__), '..', '..', 'host', 'a32', 'a32_svcabi.h')
        with open(path) as f: self.assertEqual(f.read(), svcabi.c_header())


if __name__ == '__main__':
    unittest.main()


class Mutations(unittest.TestCase):
    def test_swapped_pair_is_caught(self):
        w = svcabi.wrappers(img(GETINFO), 0, 4 * len(GETINFO))[0]
        row = svcabi.TABLE[0x29]
        self.assertNotEqual(svcabi.check(w, row._replace(ins={**row.ins, 3: (3, 0)})), [])

    def test_two_singles_accept_adjacent_words(self):   # CreateThread: priority and core from adjacent stack words
        words = [0xE92D0011, 0xE59D0008, 0xE59D400C, 0xEF000008, 0xE59D2000, 0xE5821000, 0xE28DD004, 0xE8BD0010, BX]
        w = svcabi.wrappers(img(words), 0, 4 * len(words))[0]
        self.assertEqual(svcabi.check(w), [])


BX = 0xE12FFF1E
