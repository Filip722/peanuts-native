#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 davdxpx
"""Fix tables: every compat.tsv a kit carries follows the rules of crates/rt-gpu-hal compat.rs.

Columns (tab-separated, after a header line; `#` lines are comments):
id match effect value evidence added review why. The problem texts are the reader's, so a row this gate
passes is a row the reader keeps. A row past its review date is a warning: the reader still applies it
for 90 days, then not.

  check_compat.py [PATH...]   check every compat.tsv under PATH (default: kits/ and tests/fixtures/compat/)
"""

from __future__ import annotations

import argparse
import datetime
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SWITCHES = ROOT / "crates/rt-gpu-hal/compat_switches.txt"
ENV_SWITCHES = ROOT / "peanuts-docs/reference/env_switches.tsv"
DEFAULT_PATHS = ("kits", "tests/fixtures/compat")
COLUMNS = ("id", "match", "effect", "value", "evidence", "added", "review", "why")
GRACE_DAYS = 90
# effects the design names that have no consumer in the core yet
NOT_YET = ("pipeline_variant", "hal_fact")
MATCH_KEYS = {
    "vendor": "hex",
    "device": "hex",
    "driver_id": "decimal",
    "driver": "hex or a hex range lo..hi with lo <= hi",
    "driver_tag": "a tag or -",
    "title": "16 hex digits, not all 0",
    "shader": "16 hex digits",
    "spv_hash": "64 hex digits",
}

HEX32 = re.compile(r"(?:0[xX])?[0-9a-fA-F]{1,8}")
DECIMAL = re.compile(r"[0-9]{1,10}")
KEY64 = re.compile(r"[0-9a-fA-F]{16}")
HASH = re.compile(r"[0-9a-fA-F]{64}")
ID = re.compile(r"[a-z0-9-]+")
SWITCH = re.compile(r"(DM_[A-Z0-9_]+)=(.+)", re.S)
SPV = re.compile(r"[A-Za-z0-9._-]+\.spv")
DATE = re.compile(r"[0-9]{4}-[0-9]{2}-[0-9]{2}")


def switches(path: Path = SWITCHES) -> set[str]:
    names = (ln.split("#")[0].strip() for ln in path.read_text(encoding="utf-8").splitlines())
    return {n for n in names if n}


def documented(path: Path = ENV_SWITCHES) -> set[str]:
    """The switches peanuts-docs/reference/env_switches.tsv documents (its first column)."""
    return {ln.split("\t")[0] for ln in path.read_text(encoding="utf-8").splitlines() if ln.startswith("DM_")}


def hex32(s: str) -> int | None:
    return int(s.removeprefix("0x").removeprefix("0X"), 16) if HEX32.fullmatch(s) else None


def match_value(k: str, v: str) -> bool:
    if k in ("vendor", "device"):
        return hex32(v) is not None
    if k == "driver_id":
        return bool(DECIMAL.fullmatch(v)) and int(v) <= 0xFFFFFFFF
    if k == "driver":
        lo, _, hi = v.partition("..") if ".." in v else (v, "", v)
        a, b = hex32(lo), hex32(hi)
        return a is not None and b is not None and a <= b
    if k == "driver_tag":
        return v != ""
    if k == "title":
        return bool(KEY64.fullmatch(v)) and int(v, 16) != 0
    if k == "shader":
        return bool(KEY64.fullmatch(v))
    return bool(HASH.fullmatch(v))


def check_match(text: str) -> tuple[str | None, set[str]]:
    """The first problem of a match column, and its keys."""
    seen: set[str] = set()
    for part in text.split(";") if text else []:
        if "=" not in part:
            return f"match part '{part}' is not key=value", seen
        k, v = part.split("=", 1)
        if k not in MATCH_KEYS:
            return f"unknown match key '{k}'", seen
        if k in seen:
            return f"match key '{k}' given twice", seen
        seen.add(k)
        if not match_value(k, v):
            return f"match {k}={v} is not {MATCH_KEYS[k]}", seen
    return None, seen


def check_effect(effect: str, v: str, keys: set[str], allowed: set[str]) -> str | None:
    if effect == "switch":
        m = SWITCH.fullmatch(v)
        if not m:
            return f"switch value '{v}' is not DM_NAME=value"
        if m.group(1) not in allowed:
            return f"switch {m.group(1)} is not in compat_switches.txt"
    elif effect == "spv_replace":
        if not SPV.fullmatch(v):
            return f"spv_replace value '{v}' is not a .spv file name"
        if "shader" not in keys:
            return "spv_replace needs shader in match"
        return None
    elif effect == "draw_skip":
        if not KEY64.fullmatch(v):
            return f"draw_skip value '{v}' is not 16 hex digits"
    elif effect in NOT_YET:
        return f"effect {effect} is not available yet"
    else:
        return f"unknown effect '{effect}'"
    # the module's keys say which module a replacement is for; nothing else is matched per module
    for k in ("shader", "spv_hash"):
        if k in keys:
            return f"match key '{k}' is only for spv_replace"
    return None


def date(s: str) -> datetime.date | None:
    if not DATE.fullmatch(s):
        return None
    try:
        return datetime.date(int(s[:4]), int(s[5:7]), int(s[8:]))
    except ValueError:
        return None


def check_row(cols: list[str], ids: dict[str, int], allowed: set[str]) -> str | None:
    """The first problem of a row, as compat.rs `parse_row` finds it."""
    if len(cols) != len(COLUMNS):
        return f"{len(cols)} columns, {len(COLUMNS)} expected"
    rid, when, effect, value, evidence, added, review, why = (c.strip() for c in cols)
    if not ID.fullmatch(rid):
        return f"id '{rid}' is not [a-z0-9-]+"
    if rid in ids:
        return f"id '{rid}' already used on line {ids[rid]}"
    problem, keys = check_match(when)
    problem = problem or check_effect(effect, value, keys, allowed)
    if problem:
        return problem
    if not evidence:
        return "evidence is empty"
    a, r = date(added), date(review)
    if a is None:
        return f"added '{added}' is not a date YYYY-MM-DD"
    if r is None:
        return f"review '{review}' is not a date YYYY-MM-DD"
    if r <= a:
        return f"review {review} is not after added {added}"
    if not why:
        return "why is empty"
    return None


def check_file(path: Path, allowed: set[str], today: datetime.date) -> tuple[list[str], list[str]]:
    """Problems and warnings of one compat.tsv, each prefixed with its path."""
    try:
        text = path.read_bytes().decode("utf-8")
    except UnicodeDecodeError as e:
        return [f"{path}: not UTF-8 (byte {e.start})"], []
    problems: list[str] = []
    warnings: list[str] = []
    ids: dict[str, int] = {}
    header = False
    for n, raw in enumerate(text.split("\n"), 1):
        raw = raw.removesuffix("\r")
        if "\r" in raw:
            problems.append(f"{path}: line {n}: carriage return without a line feed")
            continue
        if "\0" in raw:
            problems.append(f"{path}: line {n}: NUL byte")
            continue
        if not raw.strip() or raw.startswith("#"):
            continue
        cols = raw.split("\t")
        if not header:
            if tuple(c.strip() for c in cols) != COLUMNS:
                problems.append(f"{path}: line {n}: the header must be: {', '.join(COLUMNS)}")
                break
            header = True
            continue
        problem = check_row(cols, ids, allowed)
        if problem:
            problems.append(f"{path}: line {n}: {problem}")
            continue
        rid, when, effect, value, _, _, review, _ = (c.strip() for c in cols)
        ids[rid] = n
        if effect == "spv_replace":
            if not (path.parent / value).is_file():
                problems.append(f"{path}: line {n}: spv_replace file '{value}' is not next to compat.tsv")
            if "spv_hash" not in check_match(when)[1]:
                warnings.append(f"{path}: line {n}: spv_replace without spv_hash replaces every build of the shader")
        late = (today - date(review)).days
        if late > GRACE_DAYS:
            warnings.append(f"{path}: line {n}: review overdue since {review}; no longer applied")
        elif late > 0:
            warnings.append(f"{path}: line {n}: review overdue since {review}")
    return problems, warnings


def tables(paths: list[Path]) -> list[Path]:
    found: list[Path] = []
    for p in paths:
        if p.is_file():
            found.append(p)
        elif p.is_dir():
            found += sorted(p.rglob("compat.tsv"))
    return found


def check(paths: list[Path], today: datetime.date | None = None) -> tuple[list[str], list[str]]:
    allowed = switches()
    today = today or datetime.date.today()
    problems = [f"{SWITCHES.name}: {s} is not in {ENV_SWITCHES.name}" for s in sorted(allowed - documented())]
    problems += [f"{p}: no such file or folder" for p in paths if not p.exists()]
    warnings: list[str] = []
    for t in tables(paths):
        p, w = check_file(t, allowed, today)
        problems += p
        warnings += w
    return problems, warnings


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("paths", nargs="*", type=Path, help="files or folders to search for compat.tsv")
    args = parser.parse_args()
    # the default folders are checked only where they exist
    paths = args.paths or [p for p in (ROOT / d for d in DEFAULT_PATHS) if p.exists()]
    problems, warnings = check(paths)
    for w in warnings:
        print(f"check_compat: warning: {w}", file=sys.stderr)
    if problems:
        print("check_compat: FAILED", file=sys.stderr)
        for p in problems:
            print(f"  {p}", file=sys.stderr)
        return 1
    print(f"check_compat: ok ({len(tables(paths))} table(s))")
    return 0


if __name__ == "__main__":
    sys.exit(main())
