# Knowledge ledger

One TSV per C source. A row is an issue reference, a `PEANUTS:` note or a driver-naming comment
that must survive when the C is replaced.

| Column | Content |
|---|---|
| `line` | line of the comment at the last update, `-` once the comment is gone |
| `ref` | issue reference, `PEANUTS` / `driver` for a comment without one, or `note` for one listed by hand |
| `note` | the comment text |
| `disposition` | `open`, `test`, `corpus`, `quirk` or `obsolete` |
| `proof` | the test, corpus frame or quirk that covers it, or why it is obsolete |
| `phase` | rewrite phase that replaces the code, empty until assigned |
| `function` | function holding the comment or directly below it, empty at file scope |

A row counts as open until it has a disposition other than `open` and a proof. An open row may
carry `plan: test|corpus|quirk - ...` in `proof`; it stays open until that cover exists. A test or
quirk closes a row only if it lives under `crates/`, because a test of a C header goes with the
header. Only
`disposition` and `proof` are edited by hand.

A comment with no marker is listed by adding a row with ref `note`, its text and disposition
`open`, then running `--update` for that file.

```sh
python scripts/check_knowledge_ledger.py                      # check
python scripts/check_knowledge_ledger.py --update             # refresh every ledger
python scripts/check_knowledge_ledger.py --update vka_pso.c   # start a ledger
```

The check fails while a row is open and its comment, function or file is deleted or moved, when
a ledgered source holds a note that is not listed, and, against a base revision (`--base`),
when an open row was removed or a C source with notes was deleted without a ledger. Updating
never drops a row. A reworded comment gets a new open row; close the old one as `obsolete` and
name the new one. A function with open rows cannot be renamed; give its rows a disposition first.
