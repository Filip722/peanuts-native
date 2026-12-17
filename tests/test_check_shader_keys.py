# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 davdxpx
"""Unit tests for scripts/check_shader_keys.py."""

from pathlib import Path
import shutil
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import check_shader_keys as csk  # noqa: E402


class CheckShaderKeysTest(unittest.TestCase):
    def test_comparisons_count(self) -> None:
        self.assertEqual(csk.count("if (sh->key == 0x14a8aaf3e0a9edbdull) x();\n"), 1)
        self.assertEqual(csk.count("if (0x14a8aaf3e0a9edbdULL != prog_hash) x();\n"), 1)
        self.assertEqual(csk.count("switch (k) {\n case 0xc2fc2ddd604c25e7ull: case 0x4f41ccf24f163e0dull:\n return 1; }\n"), 1, "one line")
        self.assertEqual(csk.count("if (keys[i] == 0x0a56002cdc7e1fceu) x();\n"), 1)
        self.assertEqual(csk.count("if (s->key == UINT64_C(0x8094803e3085cb63) && on) x();\n"), 1, "UINT64_C")
        self.assertEqual(csk.count("if (s->key == (uint64_t)0x8094803e3085cb63) x();\ncase UINT64_C(0x8094803e3085cb63):\n"), 2, "a cast, a UINT64_C case label")
        self.assertEqual(csk.count("if (UINT64_C(0x8094803e3085cb63) == s->key) x();\n"), 1, "UINT64_C on the left")

    def test_what_is_no_shader_key(self) -> None:
        self.assertEqual(csk.count("uint64_t h = 0xcbf29ce484222325ull;   // FNV-1a offset basis\nh *= 0x100000001b3ull;\n"), 0, "a hash seed is no comparison")
        self.assertEqual(csk.count("if (flags == 0x84) x();\nif (addr == 0x0000000080000000ull) y();\n"), 0, "short literals and non-key operands")
        self.assertEqual(csk.count("// sh->key == 0x14a8aaf3e0a9edbdull\n/* case 0x14a8aaf3e0a9edbdull: */\n"), 0, "comments")

    def test_ratchet(self) -> None:
        self.assertEqual(csk.problems({"engine/a.c": 2}, {"engine/a.c": 2}), [])
        self.assertEqual(csk.problems({"engine/a.c": 1}, {"engine/a.c": 2}), [], "below the ceiling is fine")
        self.assertEqual(len(csk.problems({"engine/a.c": 3}, {"engine/a.c": 2})), 1)
        self.assertEqual(len(csk.problems({"engine/b.c": 1}, {})), 1, "a new file may hold none")

    def test_tests_and_game_mods_are_not_scanned(self) -> None:
        tmp = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, tmp, ignore_errors=True)
        for rel in ("engine/gfx/a.c", "engine/gfx/tests/t_a.c", "engine/mods/game/m.c"):
            (tmp / rel).parent.mkdir(parents=True, exist_ok=True)
            (tmp / rel).write_text("int f(uint64_t key) { return key == 0x14a8aaf3e0a9edbdull; }\n", encoding="utf-8")
        self.assertEqual(csk.scan(tmp), {"engine/gfx/a.c": 1})

    def test_repository_within_baseline(self) -> None:
        import json
        ceilings = json.loads(csk.BASELINE_PATH.read_text(encoding="utf-8"))["ceilings"]
        self.assertEqual(csk.problems(csk.scan(ROOT), ceilings), [])


if __name__ == "__main__":
    unittest.main()
