# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 davdxpx
"""Unit tests for scripts/check_compat.py."""

import datetime
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import check_compat as cc  # noqa: E402

SAMPLE = ROOT / "tests/fixtures/compat/sample/compat.tsv"
HEADER = "\t".join(cc.COLUMNS)
TODAY = datetime.date(2026, 12, 17)
TAIL = "\t20261217-152744-2126636-x\t2026-12-17\t2027-06-17\tA test row."


def row(rid: str, when: str, effect: str, value: str, tail: str = TAIL) -> str:
    return f"{rid}\t{when}\t{effect}\t{value}{tail}"


class CheckCompatTest(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)

    def table(self, *lines: str, name: str = "kit") -> Path:
        path = self.tmp / name / "compat.tsv"
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
        return path

    def problems(self, *rows: str) -> list[str]:
        path = self.table("# comment", HEADER, *rows)
        problems, _ = cc.check([self.tmp], TODAY)
        return [p.removeprefix(f"{path}: ") for p in problems]

    def test_sample_passes(self) -> None:
        self.assertEqual(cc.check([SAMPLE.parent], TODAY), ([], []))

    def test_repository_tables_pass(self) -> None:
        self.assertEqual(cc.check([ROOT / d for d in cc.DEFAULT_PATHS])[0], [])

    def test_nothing_found_is_ok_a_missing_path_is_not(self) -> None:
        self.assertEqual(cc.check([self.tmp], TODAY), ([], []))
        self.assertEqual(cc.check([self.tmp / "none"], TODAY)[0], [f"{self.tmp / 'none'}: no such file or folder"])

    def test_good_rows(self) -> None:
        self.assertEqual(
            self.problems(
                row("a", "", "switch", "DM_VK_PREWARM=0"),
                row("b", "vendor=0x13b5;device=1234;driver_id=18;driver=0xa000000..0xa3fffff", "draw_skip", "14a8aaf3e0a9edbd"),
                row("c", "driver=a000000;driver_tag=-;title=0100000000010000", "switch", "DM_VK_SPV_RT=1"),
                row("d", "driver_tag=mesa-25", "switch", "DM_VK_POOL_RELAY=1"),
            ),
            [],
        )

    def test_header(self) -> None:
        path = self.table("id\tmatch\teffect", row("a", "", "switch", "DM_VK_PREWARM=0"))
        problems, _ = cc.check([path], TODAY)
        self.assertEqual(problems, [f"{path}: line 1: the header must be: {', '.join(cc.COLUMNS)}"])

    def test_bad_rows(self) -> None:
        sha = "ab" * 32
        cases = {
            "a\tb": "2 columns, 8 expected",
            row("A", "", "switch", "DM_VK_PREWARM=0"): "id 'A' is not [a-z0-9-]+",
            row("a", "vendor", "switch", "DM_VK_PREWARM=0"): "match part 'vendor' is not key=value",
            row("a", "gpu=1", "switch", "DM_VK_PREWARM=0"): "unknown match key 'gpu'",
            row("a", "vendor=1;vendor=2", "switch", "DM_VK_PREWARM=0"): "match key 'vendor' given twice",
            row("a", "vendor=xyz", "switch", "DM_VK_PREWARM=0"): "match vendor=xyz is not hex",
            row("a", "device=123456789", "switch", "DM_VK_PREWARM=0"): "match device=123456789 is not hex",
            row("a", "driver_id=0x12", "switch", "DM_VK_PREWARM=0"): "match driver_id=0x12 is not decimal",
            row("a", "driver=0x20..0x10", "switch", "DM_VK_PREWARM=0"): "match driver=0x20..0x10 is not hex or a hex range lo..hi with lo <= hi",
            row("a", "driver_tag=", "switch", "DM_VK_PREWARM=0"): "match driver_tag= is not a tag or -",
            row("a", "title=0100", "switch", "DM_VK_PREWARM=0"): "match title=0100 is not 16 hex digits, not all 0",
            row("a", "title=0000000000000000", "switch", "DM_VK_PREWARM=0"): "match title=0000000000000000 is not 16 hex digits, not all 0",
            row("a", "driver_id=" + "9" * 4300, "switch", "DM_VK_PREWARM=0"): f"match driver_id={'9' * 4300} is not decimal",
            row("a", "driver_id=4294967296", "switch", "DM_VK_PREWARM=0"): "match driver_id=4294967296 is not decimal",
            row("a", "shader=xyz", "switch", "DM_VK_PREWARM=0"): "match shader=xyz is not 16 hex digits",
            row("a", "spv_hash=ab", "switch", "DM_VK_PREWARM=0"): "match spv_hash=ab is not 64 hex digits",
            row("a", "", "patch", "x"): "unknown effect 'patch'",
            row("a", "", "switch", "VK_PREWARM=0"): "switch value 'VK_PREWARM=0' is not DM_NAME=value",
            row("a", "", "switch", "DM_VK_PREWARM="): "switch value 'DM_VK_PREWARM=' is not DM_NAME=value",
            row("a", "", "switch", "DM_GPU_ACCURACY=2"): "switch DM_GPU_ACCURACY is not in compat_switches.txt",
            row("a", "shader=bff359bda0d159d1", "spv_replace", "../x.spv"): "spv_replace value '../x.spv' is not a .spv file name",
            row("a", f"spv_hash={sha}", "spv_replace", "x.spv"): "spv_replace needs shader in match",
            row("a", "", "draw_skip", "0x14a8aaf3e0a9edbd"): "draw_skip value '0x14a8aaf3e0a9edbd' is not 16 hex digits",
            row("a", "", "pipeline_variant", "late_depth"): "effect pipeline_variant is not available yet",
            row("a", "", "hal_fact", "prewarm_step=1"): "effect hal_fact is not available yet",
            row("a", "shader=bff359bda0d159d1", "draw_skip", "14a8aaf3e0a9edbd"): "match key 'shader' is only for spv_replace",
            row("a", f"spv_hash={sha}", "switch", "DM_VK_PREWARM=0"): "match key 'spv_hash' is only for spv_replace",
            "a\t\tswitch\tDM_VK_PREWARM=0\tjob\r\t2026-12-17\t2027-06-17\tWhy.": "carriage return without a line feed",
            "a\t\tswitch\tDM_VK_PREWARM=0\tjob\0\t2026-12-17\t2027-06-17\tWhy.": "NUL byte",
            row("a", "", "draw_skip", "14a8aaf3e0a9edbd", "\t \t2026-12-17\t2027-06-17\tWhy."): "evidence is empty",
            row("a", "", "draw_skip", "14a8aaf3e0a9edbd", "\tjob\t2026-13-01\t2027-06-17\tWhy."): "added '2026-13-01' is not a date YYYY-MM-DD",
            row("a", "", "draw_skip", "14a8aaf3e0a9edbd", "\tjob\t2026-12-17\t2027-02-29\tWhy."): "review '2027-02-29' is not a date YYYY-MM-DD",
            row("a", "", "draw_skip", "14a8aaf3e0a9edbd", "\tjob\t2026-12-17\t2026-12-17\tWhy."): "review 2026-12-17 is not after added 2026-12-17",
            row("a", "", "draw_skip", "14a8aaf3e0a9edbd", "\tjob\t2026-12-17\t2027-06-17\t "): "why is empty",
        }
        for line, want in cases.items():
            with self.subTest(want=want):
                self.assertEqual(self.problems(line), [f"line 3: {want}"])

    def test_crlf_is_fine_bad_utf8_is_a_problem(self) -> None:
        path = self.table(HEADER, row("a", "", "switch", "DM_VK_PREWARM=0"))
        path.write_bytes(path.read_bytes().replace(b"\n", b"\r\n"))
        self.assertEqual(cc.check([path], TODAY), ([], []))
        path.write_bytes(HEADER.encode() + b"\n\xff\n")
        self.assertEqual(cc.check([path], TODAY)[0], [f"{path}: not UTF-8 (byte {len(HEADER) + 1})"])

    def test_duplicate_id(self) -> None:
        self.assertEqual(
            self.problems(row("a", "", "switch", "DM_VK_PREWARM=0"), row("a", "", "switch", "DM_VK_ADAPT=1")),
            ["line 4: id 'a' already used on line 3"],
        )

    def test_spv_file_next_to_the_table(self) -> None:
        line = row("a", "shader=bff359bda0d159d1", "spv_replace", "fix.spv")
        self.assertEqual(self.problems(line), ["line 3: spv_replace file 'fix.spv' is not next to compat.tsv"])
        (self.tmp / "kit" / "fix.spv").write_bytes(b"\x03\x02\x23\x07")
        self.assertEqual(self.problems(line), [])
        _, warnings = cc.check([self.tmp], TODAY)
        self.assertEqual(len(warnings), 1, "no spv_hash: a warning")
        self.assertIn("spv_replace without spv_hash", warnings[0])

    def test_review_overdue_is_a_warning(self) -> None:
        tail = "\tjob\t2026-01-01\t2026-12-01\tWhy."
        path = self.table(HEADER, row("late", "", "switch", "DM_VK_PREWARM=0", tail))
        problems, warnings = cc.check([path], TODAY)
        self.assertEqual(problems, [])
        self.assertEqual(warnings, [f"{path}: line 2: review overdue since 2026-12-01"])
        problems, warnings = cc.check([path], datetime.date(2027, 3, 2))
        self.assertEqual(warnings, [f"{path}: line 2: review overdue since 2026-12-01; no longer applied"])

    def test_main_exit_code(self) -> None:
        self.table(HEADER, row("a", "", "patch", "x"))
        argv = sys.argv
        self.addCleanup(setattr, sys, "argv", argv)
        sys.argv = ["check_compat.py", str(self.tmp)]
        self.assertEqual(cc.main(), 1)
        sys.argv = ["check_compat.py", str(SAMPLE)]
        self.assertEqual(cc.main(), 0)



class AllowList(unittest.TestCase):
    def test_every_allowed_switch_is_documented(self) -> None:
        self.assertEqual(sorted(cc.switches() - cc.documented()), [])


if __name__ == "__main__":
    unittest.main()
