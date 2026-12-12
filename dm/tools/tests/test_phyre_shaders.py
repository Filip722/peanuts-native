"""A Phyre effect's headerless compute area and its adjacent control section."""
import os
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'gfx/tools'))
old_game = os.environ.get('DM_GAME')
os.environ['DM_GAME'] = '01007BB017812000'
import shader_split as ss
if old_game is None:
    del os.environ['DM_GAME']
else:
    os.environ['DM_GAME'] = old_game


class PhyreCompute(unittest.TestCase):
    def test_headerless_compute_requires_ryhp_and_thread_group(self):
        ncode, nctl = 0x100, 0x850
        c = 4 + ncode
        data = bytearray(c + nctl)
        data[:4] = b'RYHP'
        struct.pack_into('<Q', data, 4, 1)
        data[c:c + 4] = ss.CTL_MAGIC
        struct.pack_into('<I', data, c + 0x20, nctl)
        struct.pack_into('<I', data, c + 0x704, ncode)
        struct.pack_into('<3I', data, c + 0x748, 32, 1, 1)
        self.assertEqual(ss.phyre_shaders(bytes(data), '/synthetic'),
                         [('/synthetic#PHYRE@0x4', 'cs', bytes(data[c:]), bytes(data[4:c]))])
        self.assertEqual(ss.phyre_shaders(b'RAW!' + data[4:], '/synthetic'), [])
        struct.pack_into('<I', data, c + 0x748, 0)
        self.assertEqual(ss.phyre_shaders(bytes(data), '/synthetic'), [])
        data[4:8] = ss.CS_MAGIC
        self.assertEqual(ss.phyre_shaders(bytes(data), '/synthetic'), [])
        data[4:8] = ss.GFX_MAGIC
        struct.pack_into('<I', data, 4 + 0x30, 1 << 10)
        self.assertEqual(ss.phyre_shaders(bytes(data), '/synthetic')[0][1], 'vs')
