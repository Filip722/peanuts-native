# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 davdxpx
"""Unit tests for scripts/check_rust_vendor.py (the vendored folder's rules on a made-up folder; no cargo)."""

from pathlib import Path
import shutil
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import check_rust_vendor as crv  # noqa: E402


class CheckRustVendorTest(unittest.TestCase):
    def setUp(self) -> None:
        self.v = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.v, ignore_errors=True)

    def crate(self, name: str, files: dict, repo: str = "https://example.org/x") -> None:
        d = self.v / name
        d.mkdir()
        (d / "Cargo.toml").write_text(f'[package]\nname = "{name}"\nrepository = "{repo}"\n', encoding="utf-8")
        for rel, data in files.items():
            (d / rel).parent.mkdir(parents=True, exist_ok=True)
            (d / rel).write_bytes(data)

    def test_rules(self) -> None:
        self.crate("good-1.0.0", {"LICENSE-MIT": b"mit", "src/lib.rs": b"fn f() {}", "tests/data.bin": b"\0\1"})
        self.crate("binary-2.0.0", {"LICENSE": b"x", "assets/pic.png": b"\x89PNG\0"})
        self.crate("nolicence-0.1.0", {"src/lib.rs": b""}, repo="https://example.org/other")
        self.crate("sibling-0.3.0", {"src/lib.rs": b""})   # no licence file, but good-1.0.0 of the same repository has one
        self.crate("known-1.0.0", {"LICENSE": b"x", "doc/a.bin": b"\0"})
        known = {"known/doc/a.bin": "test", "gone/x.bin": "test"}
        with mock.patch.object(crv, "KNOWN_BINARIES", known), mock.patch.object(crv, "KNOWN_NO_LICENCE", {}), mock.patch.object(crv, "SIZE_CEILING_MB", 1):
            bad, sizes = crv.faults(self.v)
        self.assertEqual(bad, [
            "binary-2.0.0/assets/pic.png: a binary file the repository would carry",
            "nolicence-0.1.0: no licence file, nor has a crate of its repository",
            "gone/x.bin: no longer vendored, or no longer binary; take it out of KNOWN_BINARIES",
        ])
        self.assertEqual(len(sizes), 5)

    def test_size_ceiling_and_known_licence_gap(self) -> None:
        self.crate("big-1.0.0", {"LICENSE": b"x", "src/data.txt": b"a" * (2 * 2**20)})
        self.crate("own-0.1.0", {"src/lib.rs": b""}, repo="https://example.org/own")
        with mock.patch.object(crv, "KNOWN_BINARIES", {}), mock.patch.object(crv, "KNOWN_NO_LICENCE", {"own": "test", "old": "test"}), \
                mock.patch.object(crv, "SIZE_CEILING_MB", 1):
            bad, _ = crv.faults(self.v)
        self.assertEqual(bad, [
            "old: has a licence file now, or is gone; take it out of KNOWN_NO_LICENCE",
            "the vendored dependencies are 2.0 MiB, over SIZE_CEILING_MB = 1",
        ])


if __name__ == "__main__":
    unittest.main()
