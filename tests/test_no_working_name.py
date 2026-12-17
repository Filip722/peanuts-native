# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 davdxpx
"""Unit tests for scripts/check_no_working_name.py."""

from pathlib import Path
import shutil
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import check_no_working_name as cnw  # noqa: E402


class CheckNoWorkingNameTest(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)

    def write(self, rel: str, text) -> str:
        p = self.tmp / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(text if isinstance(text, bytes) else text.encode("utf-8"))
        return rel

    def test_every_spelling_fails(self) -> None:
        files = [self.write(f"src/f{i}.c", f"// {s} bridge\n") for i, s in enumerate(("Core v2", "core-v2", "CORE_V2", "corev2", "Render Core", "render-core plan"))]
        self.assertEqual(len(cnw.hits(self.tmp, files)), 6)

    def test_file_name_fails(self) -> None:
        rel = self.write("tests/test_core_v2_bridge.py", "x = 1\n")
        self.assertEqual(cnw.hits(self.tmp, [rel]), [f"{rel}: file name"])

    def test_branch_list_and_neutral_text_pass(self) -> None:
        files = [self.write(".github/workflows/ci.yml", "on:\n  push:\n    branches: [main, dev, core-v2]\n"),
                 self.write("tests/test_packservice_rust_cutover.py", 'self.assertIn("branches: [dev, core-v2]", wf)\n'),
                 self.write("crates/x/src/lib.rs", "// .ushaderbytecode v2 reader; mipmap-anydpi-v26; core 0.1.5\n"),
                 self.write("blob.bin", b"\0core-v2")]
        self.assertEqual(cnw.hits(self.tmp, files), [])

    def test_branch_list_only_in_workflows(self) -> None:
        rel = self.write("docs/notes.md", "branches: [main, core-v2]\n")
        self.assertEqual(len(cnw.hits(self.tmp, [rel])), 1)
        rel = self.write(".github/workflows/ci.yml", "    branches: [Core v2 notes]\n")
        self.assertEqual(len(cnw.hits(self.tmp, [rel])), 1, "only the branch name itself")

    def test_other_separators(self) -> None:
        files = [self.write(f"src/s{i}.c", f"// {s}\n") for i, s in enumerate(("core\u2011v2", "core\u2013v2", "core  v2", "core.v2"))]
        self.assertEqual(len(cnw.hits(self.tmp, files)), 4)
        self.assertEqual(cnw.hits(self.tmp, [self.write("src/fb.c", "// Engine.Render.Core2.PlatformNvn.nro\n")]), [], "a game's own resource name")

    def test_branch_list_does_not_cover_the_rest_of_its_line(self) -> None:
        rel = self.write(".github/workflows/ci.yml", "    branches: [core-v2]   # Core v2 only\n")
        self.assertEqual(len(cnw.hits(self.tmp, [rel])), 1)

    def test_repository_is_clean(self) -> None:
        self.assertEqual(cnw.hits(ROOT, cnw.tracked(ROOT)), [])


if __name__ == "__main__":
    unittest.main()
