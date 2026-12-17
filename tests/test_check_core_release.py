# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 davdxpx
"""Unit tests for scripts/check_core_release.py."""

from pathlib import Path
import re
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import check_core_release as ccr  # noqa: E402

PUBLISHED = [f"core-0.1.{m}" for m in range(6)]   # core-0.1.0 to core-0.1.5
# a workflow line that makes a release (gh, an action, the REST API); an upload to a release's assets is not one
MAKES_RELEASE = re.compile(r"gh\s+release\s+create|action-gh-release|create-release|release-action|createRelease"
                           r"|/releases\b(?!/).*(-X\s*POST|--method\s+POST|\s-[fFd]\s)|(-X\s*POST|--method\s+POST).*/releases\b(?!/)")


class CheckCoreReleaseTest(unittest.TestCase):
    def test_next_release_passes(self) -> None:
        self.assertEqual(ccr.problems("core-0.1.6", "0.3.0.6-core.1.6", "300006", PUBLISHED), [])
        self.assertEqual(ccr.problems("core-0.1.9", "0.3.0.9-core.1.9", "300009", PUBLISHED), [], "skipping numbers still rises")

    def test_old_scheme_and_mismatches_fail(self) -> None:
        bad = ccr.problems("core-0.1.6", "0.3.0-core.1.6", "300000", PUBLISHED)
        self.assertEqual(len(bad), 2, bad)
        self.assertIn("is not '0.3.0.6-core.1.6'", bad[0])
        self.assertIn("is not 300006", bad[1])
        self.assertEqual(len(ccr.problems("core-0.1.6", "0.3.0.7-core.1.7", "300007", PUBLISHED)), 2, "version of another release")

    def test_not_above_the_last_release_fails(self) -> None:
        self.assertTrue(any("exists already" in b for b in ccr.problems("core-0.1.5", "0.3.0.5-core.1.5", "300005", PUBLISHED)))
        self.assertTrue(any("the last core release is core-0.1.7" in b for b in ccr.problems("core-0.1.6", "0.3.0.6-core.1.6", "300006", PUBLISHED + ["core-0.1.7"])))

    def test_tag_form(self) -> None:
        self.assertEqual(ccr.problems("v0.3.0-1", "0.3.0", "300000", PUBLISHED), ["tag 'v0.3.0-1' is not core-0.1.<n>"])
        self.assertTrue(any("does not fit" in b for b in ccr.problems("core-0.1.100", "0.3.0.100-core.1.100", "300100", PUBLISHED)))

    def test_upload_to_davids_release(self) -> None:
        self.assertEqual(ccr.problems("core-0.1.6", "0.3.0.6-core.1.6", "300006", PUBLISHED + ["core-0.1.6"], upload=True), [])
        self.assertEqual(ccr.problems("core-0.1.6", "0.3.0.6-core.1.6", "300006", PUBLISHED, upload=True),
                         ["tag core-0.1.6 does not exist: the release is made first (tag and notes, by David), then its files are uploaded"])
        self.assertTrue(any("the last core release is core-0.1.7" in b
                            for b in ccr.problems("core-0.1.6", "0.3.0.6-core.1.6", "300006", PUBLISHED + ["core-0.1.6", "core-0.1.7"], upload=True)))

    def test_first_release_without_tags(self) -> None:
        self.assertEqual(ccr.problems("core-0.1.1", "0.3.0.1-core.1.1", "300001", []), [])

    def test_no_workflow_makes_a_release(self) -> None:
        """David makes every release himself (tag, notes); a workflow only uploads files to one (release-preview.yml upload_to_release)"""
        for wf in sorted((ROOT / ".github" / "workflows").glob("*.y*ml")):
            for n, line in enumerate(wf.read_text(encoding="utf-8").splitlines(), 1):
                self.assertIsNone(MAKES_RELEASE.search(line) if not line.strip().startswith("#") else None, f"{wf.name}:{n} makes a release: {line.strip()}")

    def test_the_pattern(self) -> None:
        for line in ("gh release create core-0.1.6", "gh  release create x", "uses: softprops/action-gh-release@v2", "uses: ncipollo/release-action@v1",
                     "github.rest.repos.createRelease({", "curl -X POST https://api.github.com/repos/o/r/releases",
                     "curl https://api.github.com/repos/o/r/releases -X POST -d '{}'", "gh api repos/o/r/releases -f tag_name=x",
                     "gh api --method POST repos/o/r/releases"):
            self.assertIsNotNone(MAKES_RELEASE.search(line), line)
        for line in ('gh release upload "$TAG" out-release/* --clobber', "gh release view core-0.1.6", "curl -X POST https://uploads.github.com/repos/o/r/releases/1/assets"):
            self.assertIsNone(MAKES_RELEASE.search(line), line)

if __name__ == "__main__":
    unittest.main()
