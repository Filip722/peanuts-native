"""Next Level Games' older archives (Luigi's Mansion 2 HD): programs in HSOG blocks, every stage of one program together."""
import struct
import tempfile
import unittest
from pathlib import Path

from test_unity_text_glslc import ss

INDEX = bytes.fromhex('5824f3a9') + bytes([1, 1, 0, 0]) + struct.pack('<I', 7) + bytes(4) + bytes([1, 0, 2, 2]) + bytes(0x98)


def stage(sph, fill, n=0x100):
    """(control section, code area) of one stage"""
    ctl, code = bytearray(0x880), bytearray([fill]) * n
    ctl[:4] = ss.CTL_MAGIC
    struct.pack_into('<I', ctl, 0x20, 0x878)
    struct.pack_into('<I', ctl, 0x704, n)
    code[:0x34] = ss.GFX_MAGIC + bytes(0x2c) + struct.pack('<I', sph)
    return bytes(ctl), bytes(code)


def program(*stages):
    """an HSOG block: the 0x80-byte header (the control sections' offset from its end at +8), the code areas, then the control sections"""
    code, ctls = b''.join(c for _, c in stages), b''.join(c for c, _ in stages)
    h = bytearray(0x80)
    struct.pack_into('<4sHHI', h, 0, b'HSOG', 0, (1 << len(stages)) - 1, len(code))
    return bytes(h) + code + ctls


class Nlg2(unittest.TestCase):
    def split(self, data, index=INDEX):
        with tempfile.TemporaryDirectory() as directory:
            p = Path(directory) / 'material_new.dict'
            p.write_bytes(index); p.with_suffix('.data').write_bytes(data)
            return ss.scan_file((str(p), p.name))

    def test_programs_and_their_pairs(self):
        vs, ps, gs = stage(0x461, 1), stage(0x1462, 2, 0x200), stage(0x1061, 3)
        data = bytes(0x300) + program(vs, ps) + bytes(0x80) + program(stage(0x461, 4), stage(0x1462, 5), gs)
        _, keys, pairs, extra = self.split(data)
        self.assertEqual(extra, {})
        at = 0x300 + len(program(vs, ps)) + 0x80
        self.assertEqual(sorted((v[0], v[1]) for v in keys.values()), sorted([
            ('/material_new.dict#NLG2@0x300#var', 'vs'), ('/material_new.dict#NLG2@0x300#var', 'ps'),
            (f'/material_new.dict#NLG2@{at:#x}#var', 'vs'), (f'/material_new.dict#NLG2@{at:#x}#var', 'ps'), (f'/material_new.dict#NLG2@{at:#x}#var', 'gs')]))
        self.assertEqual(len(pairs), 2)

    def test_an_archive_without_programs(self):
        self.assertEqual(self.split(b'HSOG text' + bytes(0x200))[1:], ({}, set(), {}))

    def test_a_cut_program_is_named(self):
        _, keys, _, extra = self.split(program(stage(0x461, 1), stage(0x1462, 2))[:0x500])
        self.assertEqual((keys, extra[0]), ({}, 'unreadable'))


if __name__ == '__main__':
    unittest.main()
