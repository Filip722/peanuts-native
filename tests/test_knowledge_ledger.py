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

    def names(self, text: str) -> list[str]:
        return [n for n, _, _ in kl.functions(kl.parse(text)[1], text)]

    def test_functions_inside_extern_c(self) -> None:
        text = '#ifdef __cplusplus\nextern "C" {\n#endif\nstatic inline int f(void) { return 0; }\n#ifdef __cplusplus\n}\n#endif\n'
        self.assertEqual(self.names(text), ["f"])
        self.assertEqual(self.names('extern "C" {\nint g(void) { return 0; }\n}\n'), ["g"])

    def test_braces_in_both_preprocessor_branches(self) -> None:
        text = (
            "void f(void) {\n#if A\n    if (x) { a();\n#else\n    if (y) { b();\n#endif\n    }\n}\n"
            "void g(void) {\n    if (z) { c(); }\n}\n"
            "#ifdef B\nvoid h(void) { }\n#else\nvoid i(void) { }\n#endif\n"
        )
        self.assertEqual(self.names(text), ["f", "g", "h", "i"])

    def test_else_stub_does_not_claim_the_if_branch(self) -> None:
        text = (
            "#ifdef __ANDROID__\n// PEANUTS: about a\nstatic void real_a(void) { x(); }\n"
            "// PEANUTS: about b\nstatic void real_b(void) { x(); }\n#else\nstatic void stub(void) {}\n#endif\n"
        )
        self.assertEqual([r["function"] for r in kl.extract(text)[0]], ["real_a", "real_b"])

    def test_macro_defined_functions_have_their_own_names(self) -> None:
        text = 'HOOK(eglA, int, void) { return 0; }\nHOOK(eglB, int, void) { return 0; }\nHLE_FORCE("nvnX", "why") { }\n'
        self.assertEqual(self.names(text), ["HOOK(eglA)", "HOOK(eglB)", "HLE_FORCE(nvnX)"])

    def test_driver_names_inside_identifiers_and_shader_sources(self) -> None:
        self.assertEqual(len(kl.extract("// VK_QCOM_queue_perf_hint\n// normalise\n")[0]), 1)
        self.write("#version 450\n// Mali: keep this\nvoid main() {}\n", "engine/gfx/vk_android/x.comp")
        kl.update(self.tmp, [], "", every=True)
        self.assertTrue(self.ledger.with_name("x.comp.tsv").exists())

    def test_comment_without_a_marker_listed_by_hand(self) -> None:
        self.write(SOURCE + "// the upload goes first\nint u;\n")
        by_hand = dict.fromkeys(kl.COLUMNS, "")
        by_hand.update(ref="note", note="the upload goes first", disposition="open")
        kl.write_ledger(self.ledger, self.rows() + [by_hand])
        kl.update(self.tmp, [], "1")
        self.assertIn(("note", "open"), [(r["ref"], r["disposition"]) for r in self.rows()])
        self.assertEqual(kl.check(self.tmp), [])
        self.write(SOURCE)
        self.assertTrue(any("is gone" in p for p in kl.check(self.tmp)))

    def test_dry_run_writes_nothing(self) -> None:
        other = "engine/gfx/nvn/other.c"
        self.write("// PEANUTS: keep me\n", other)
        kl.update(self.tmp, [], "1", every=True, dry_run=True)
        self.assertFalse(self.ledger.with_name("other.c.tsv").exists())
        kl.update(self.tmp, [], "1", every=True)
        self.assertTrue(self.ledger.with_name("other.c.tsv").exists())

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

    def test_update_does_not_move_open_rows_to_the_next_function(self) -> None:
        start = SOURCE.index("static int __")
        end = SOURCE.index("// Turnip")
        self.write(SOURCE[:start] + "void other(void) {}\n" + SOURCE[end:])
        kl.update(self.tmp, [], "1")
        self.assertEqual(self.rows()[0]["function"], "push")
        self.assertTrue(any("push()" in p for p in kl.check(self.tmp)))

    def test_closed_twin_does_not_cover_open_note(self) -> None:
        two = "void f(void) {\n    // PEANUTS: same\n}\nvoid g(void) {\n    // PEANUTS: same\n}\n"
        self.write(two)
        kl.update(self.tmp, [], "1")
        rows = self.rows()
        for r in rows:
            if r["function"] != "g":
                r.update(disposition="test", proof="tests/x")
        kl.write_ledger(self.ledger, rows)
        self.write(two.replace("void g(void) {\n    // PEANUTS: same\n", "void g(void) {\n"))
        self.assertTrue(any("is gone" in p for p in kl.check(self.tmp)))

    def test_closed_twin_in_the_same_place_does_not_cover_open_note(self) -> None:
        two = "// PEANUTS: same\nint a;\n// PEANUTS: same\nint b;\n"
        self.ledger.unlink()
        self.write(two)
        kl.update(self.tmp, ["vka_x.c"], "1")
        rows = self.rows()
        rows[0].update(disposition="test", proof="tests/x")
        kl.write_ledger(self.ledger, rows)
        self.write("// PEANUTS: same\nint a;\nint b;\n")
        self.assertTrue(any("is gone" in p for p in kl.check(self.tmp)))
        kl.update(self.tmp, [], "1")
        self.assertEqual([(r["line"], r["disposition"]) for r in self.rows()], [("1", "test"), ("-", "open")])
        self.assertTrue(any("is gone" in p for p in kl.check(self.tmp)))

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

    def commit(self) -> None:
        env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
        for args in (["init", "-q"], ["add", "-A"], ["commit", "-q", "--no-verify", "-m", "base"]):
            subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@t", *args],
                           cwd=self.tmp, env=env, check=True, capture_output=True)

    def test_base_twin_closed_earlier_does_not_hide_a_removed_row(self) -> None:
        two = "void f(void) {\n    // PEANUTS: same\n}\nvoid g(void) {\n    // PEANUTS: same\n}\n"
        self.ledger.unlink()
        self.write(two)
        kl.update(self.tmp, ["vka_x.c"], "1")
        closed, opened = self.rows()
        closed.update(disposition="test", proof="tests/x")
        kl.write_ledger(self.ledger, [closed, opened])
        self.commit()
        self.write(two[: two.index("void g")])
        self.assertIn("are gone: g", "\n".join(kl.check(self.tmp, "HEAD")))
        kl.write_ledger(self.ledger, [closed])
        self.assertIn("were removed", "\n".join(kl.check(self.tmp, "HEAD")))

    def test_base_closed_twin_told_apart_while_the_open_row_stays(self) -> None:
        rows = self.rows()
        closed = dict(rows[0], line="-", disposition="obsolete", proof="reworded in place")
        kl.write_ledger(self.ledger, [*rows, closed])
        self.commit()
        apart = dict(closed, note=closed["note"] + " (earlier wording)")
        kl.write_ledger(self.ledger, [*rows, apart])
        self.assertEqual(kl.check(self.tmp, "HEAD"), [])
        kl.write_ledger(self.ledger, [*rows[1:], apart])  # the open row itself removed
        self.assertIn("were removed", "\n".join(kl.check(self.tmp, "HEAD")))

    def test_base_catches_removed_rows_and_unlisted_files(self) -> None:
        other = "engine/gfx/nvn/other.c"
        self.write("// PEANUTS: keep me\n", other)
        self.commit()
        self.assertEqual(kl.check(self.tmp, "HEAD"), [])
        empty = self.ledger.with_name("other.c.tsv")
        kl.write_ledger(empty, [])
        (self.tmp / other).unlink()
        self.assertIn("other.c: deleted", "\n".join(kl.check(self.tmp, "HEAD")))
        empty.unlink()
        rows = self.rows()
        moved = [dict(r, function="") for r in rows]  # hand-relabelled, function deleted
        kl.write_ledger(self.ledger, moved)
        self.write(SOURCE.replace("void quad(void)", "void quad2(void)"))
        self.assertIn("are gone: quad", "\n".join(kl.check(self.tmp, "HEAD")))
        kl.write_ledger(self.ledger, rows)
        self.ledger.unlink()
        (self.tmp / REL).unlink()
        problems = "\n".join(kl.check(self.tmp, "HEAD"))
        self.assertIn("were removed", problems)
        self.assertIn("other.c: deleted", problems)


if __name__ == "__main__":
    unittest.main()
