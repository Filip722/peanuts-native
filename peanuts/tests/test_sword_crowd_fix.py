import importlib.util
from pathlib import Path
import struct
import unittest

script = Path(__file__).resolve().parents[1] / "scripts/sword_crowd_fix.py"
spec = importlib.util.spec_from_file_location("sword_crowd_fix", script)
fix = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fix)


class SwordCrowdFixTest(unittest.TestCase):
    def test_60_fps_holds_the_authored_atlas_sample_between_original_frames(self):
        original = struct.pack("<3f", 0.25, 1.75, 0.5)
        retimed = fix.repeat_samples(original)
        self.assertEqual(struct.unpack("<I5f", retimed), (5, 0.25, 0.25, 1.75, 1.75, 0.5))

    def test_unverified_archive_is_rejected(self):
        with self.assertRaisesRegex(ValueError, "does not match"):
            fix.retime_archive(b"another archive")


if __name__ == "__main__":
    unittest.main()
