"""free_gaps (dm/tools/a32/low4g.py): the free ranges below 4 GB in a /proc/<pid>/maps text."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from a32.low4g import free_gaps   # noqa: E402

MAPS = """02000000-22000000 rw-p 00000000 00:00 0                                  [anon:dalvik-main space]
22000000-22100000 rw-p 00000000 00:00 0                                  [anon:dalvik-main space 1]
70000000-71000000 r--p 00000000 fd:00 123                                /system/framework/boot.art
7fff0000-ffff0000 rw-p 00000000 00:00 0
5e00000000-5e00001000 r-xp 00000000 00:00 0                              [anon:above 4 GB]
"""


class FreeGaps(unittest.TestCase):
    def test_gaps_sorted_by_size_with_adjacent_maps_merged(self):
        self.assertEqual(free_gaps(MAPS), [(0x22100000, 0x70000000), (0x71000000, 0x7FFF0000), (0x10000, 0x2000000), (0xFFFF0000, 0x100000000)])

    def test_mappings_above_4gb_ignored_and_floor_respected(self):
        self.assertEqual(free_gaps('5e00000000-5e00001000 r-xp 0 00:00 0\n'), [(0x10000, 0x100000000)])

    def test_mapping_crossing_4gb_ends_the_space(self):
        self.assertEqual(free_gaps('f0000000-100010000 rw-p 0 00:00 0\n'), [(0x10000, 0xF0000000)])


if __name__ == '__main__':
    unittest.main()
