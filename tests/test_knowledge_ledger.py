"""Unit tests for scripts/check_knowledge_ledger.py."""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import check_knowledge_ledger as kl  # noqa: E402

REL = "engine/gfx/vk_android/vka_x.c"
SOURCE = """\
#include "a.h"
static const char *s = "// PEANUTS: in a string #99 {";
/* #888: push descriptors
 * crash the driver */
static int __attribute__((unused)) push(int a) {
    if (a) { return 1; }   // PEANUTS(upstream-candidate): bounded
    return 0;   // PEANUTS: bounded
}

// Turnip shuffles quads here
// (second line)
void quad(void)
{
    x();   // see igawa6/peanuts-native#489 and issue 283
}
// PEANUTS end
int plain;   // nothing to keep
"""


class KnowledgeLedgerTest(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)
        self.write(SOURCE)
        self.ledger = self.tmp / kl.LEDGER_DIR / "vka_x.c.tsv"
        kl.update(self.tmp, ["vka_x.c"], "1")

    def write(self, text: str, rel: str = REL) -> None:
        p = self.tmp / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(text, encoding="utf-8", newline="\n")

    def rows(self) -> list[dict[str, str]]:
        return kl.read_ledger(self.ledger.read_text(encoding="utf-8"))

    def close(self, *refs: str) -> None:
        rows = self.rows()
        for r in rows:
            if not refs or r["ref"] in refs:
                r.update(disposition="test", proof="tests/x")
        kl.write_ledger(self.ledger, rows)

    def test_extraction(self) -> None:
        self.assertEqual(
            [(r["line"], r["ref"], r["function"], r["disposition"], r["phase"]) for r in self.rows()],
            [
                ("3", "#888", "push", "open", "1"),
                ("6", "PEANUTS", "push", "open", "1"),
                ("7", "PEANUTS", "push", "open", "1"),
                ("10", "driver", "quad", "open", "1"),
                ("14", "igawa6/peanuts-native#489", "quad", "open", "1"),
                ("14", "issue 283", "quad", "open", "1"),
            ],
        )
        self.assertEqual(self.rows()[0]["note"], "#888: push descriptors crash the driver")
        self.assertNotIn(b"\r", self.ledger.read_bytes())
        self.assertEqual(kl.check(self.tmp), [])

    def test_rerun_keeps_dispositions_and_vanished_rows(self) -> None:
        self.close("#888", "driver")
        self.write("\n\n" + SOURCE.replace("Turnip shuffles", "Turnip swaps"))
        kl.update(self.tmp, [], "2")
        rows = {(r["ref"], r["note"]): r for r in self.rows()}
        moved = rows[("#888", "#888: push descriptors crash the driver")]
        self.assertEqual((moved["line"], moved["disposition"], moved["proof"]), ("5", "test", "tests/x"))
        gone = rows[("driver", "Turnip shuffles quads here (second line)")]
        self.assertEqual((gone["line"], gone["disposition"]), ("-", "test"))
        new = rows[("driver", "Turnip swaps quads here (second line)")]
        self.assertEqual((new["disposition"], new["phase"]), ("open", "2"))
        first = self.ledger.read_bytes()
        kl.update(self.tmp, [], "3")
        self.assertEqual(self.ledger.read_bytes(), first)

    def test_deleted_file(self) -> None:
        (self.tmp / REL).unlink()
        self.assertIn("file deleted", kl.check(self.tmp)[0])
        self.close()
        self.assertEqual(kl.check(self.tmp), [])

    def test_deleted_function_and_comment(self) -> None:
        start, end = SOURCE.index("static int __"), SOURCE.index("// Turnip")
        self.write(SOURCE[:start] + SOURCE[end:])  # the comment above the function survives
        self.assertTrue(any("push()" in p for p in kl.check(self.tmp)))
        self.close("#888", "PEANUTS")
        self.assertEqual(kl.check(self.tmp), [])

    def test_one_of_two_equal_notes_removed(self) -> None:
        self.write(SOURCE.replace("x();", "x();   // PEANUTS: bounded\n   "))
        kl.update(self.tmp, [], "1")
        self.write(SOURCE)
        self.assertTrue(any("is gone" in p for p in kl.check(self.tmp)))

    def test_close_needs_proof_and_known_disposition(self) -> None:
        rows = self.rows()
        for r in rows:
            r["disposition"] = "obsolete"
        kl.write_ledger(self.ledger, rows)
        (self.tmp / REL).unlink()
        self.assertTrue(kl.check(self.tmp))
        for r in rows:
            r.update(disposition="done", proof="x")
        kl.write_ledger(self.ledger, rows)
        self.assertIn("unknown disposition", kl.check(self.tmp)[0])

    def test_note_missing_from_ledger(self) -> None:
        self.write(SOURCE + "// PEANUTS: new fix\n")
        self.assertIn("not in the ledger", kl.check(self.tmp)[0])

    def test_base_catches_removed_rows_and_unlisted_files(self) -> None:
        env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}

        def git(*args: str) -> None:
            subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@t", *args],
                           cwd=self.tmp, env=env, check=True, capture_output=True)

        other = "engine/gfx/nvn/other.c"
        self.write("// PEANUTS: keep me\n", other)
        git("init", "-q")
        git("add", "-A")
        git("commit", "-q", "--no-verify", "-m", "base")
        self.assertEqual(kl.check(self.tmp, "HEAD"), [])
        empty = self.ledger.with_name("other.c.tsv")
        kl.write_ledger(empty, [])
        (self.tmp / other).unlink()
        self.assertIn("other.c: deleted", "\n".join(kl.check(self.tmp, "HEAD")))
        empty.unlink()
        self.ledger.unlink()
        (self.tmp / REL).unlink()
        problems = "\n".join(kl.check(self.tmp, "HEAD"))
        self.assertIn("were removed", problems)
        self.assertIn("other.c: deleted", problems)


if __name__ == "__main__":
    unittest.main()
