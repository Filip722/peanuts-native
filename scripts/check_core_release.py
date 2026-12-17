#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 davdxpx
"""Refuses a core test release whose version would not install over the last one (peanuts-docs/project/RELEASING.md, "Core test releases").
A core release is tagged core-0.1.<n>, its app version is 0.3.0.<n>-core.1.<n> and its version code 300000 + n: what app/build.gradle computes for
0.3.0.<n>, so Android and the updater (ApkCheck) take it over every earlier core release. The release before it is the newest core-0.1.<m> tag; n must
be above m. Releases up to core-0.1.5 were built as 0.3.0-core.1.<m> with the version code given by hand (core-0.1.5: 300005).
  check_core_release.py --tag core-0.1.6 --version 0.3.0.6-core.1.6 --version-code 300006 [--remote origin] [--upload]
Without --remote the local tags are read (fetch them first); with it, the remote's (git ls-remote), as the release workflow does. David makes each
release himself (tag and notes); a workflow only uploads files to it. --upload is that case: the tag must exist and be the newest core tag."""
from __future__ import annotations

import argparse
import re
import subprocess
import sys

TAG = re.compile(r"core-0\.1\.(0|[1-9][0-9]*)")   # ASCII digits, no leading zero
MAX_N = 99   # the version code formula's W (app/build.gradle): up to 99


def core_tags(remote: str | None) -> list[str]:
    if remote:
        out = subprocess.run(["git", "ls-remote", "--tags", "--refs", remote, "refs/tags/core-*"], capture_output=True, text=True, check=True).stdout
        return [l.split("refs/tags/", 1)[1] for l in out.splitlines() if "refs/tags/" in l]
    return subprocess.run(["git", "tag", "-l", "core-*"], capture_output=True, text=True, check=True).stdout.split()


def problems(tag: str, version: str, version_code: str, existing: list[str], upload: bool = False) -> list[str]:
    m = TAG.fullmatch(tag)
    if not m:
        return [f"tag {tag!r} is not core-0.1.<n>"]
    n = int(m.group(1))
    out = []
    if not 1 <= n <= MAX_N:
        out.append(f"tag {tag}: n = {n} does not fit the version code (1 to {MAX_N})")
    want = f"0.3.0.{n}-core.1.{n}"
    if version != want:
        out.append(f"version {version!r} is not {want!r} (tag {tag})")
    if version_code != str(300000 + n):
        out.append(f"version code {version_code!r} is not {300000 + n} (0.3.0.{n}, as app/build.gradle computes it)")
    if upload and tag not in existing:
        out.append(f"tag {tag} does not exist: the release is made first (tag and notes, by David), then its files are uploaded")
    elif not upload and tag in existing:
        out.append(f"tag {tag} exists already")
    prev = max((int(t.group(1)) for t in map(TAG.fullmatch, existing) if t and t.group(0) != tag), default=None)
    if prev is not None and n <= prev:
        out.append(f"tag {tag}: the last core release is core-0.1.{prev}; the next one is core-0.1.{prev + 1} or later, or its version code does not rise")
    return out


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--tag", required=True)
    ap.add_argument("--version", required=True)
    ap.add_argument("--version-code", required=True)
    ap.add_argument("--remote", help="read the core-* tags from this remote instead of the local tags")
    ap.add_argument("--upload", action="store_true", help="the files of an existing release: its tag must exist and be the newest core tag")
    a = ap.parse_args(argv)
    bad = problems(a.tag, a.version, a.version_code, core_tags(a.remote), a.upload)
    for b in bad:
        print("check_core_release: " + b, file=sys.stderr)
    if not bad:
        print(f"check_core_release: {a.tag} = {a.version} ({a.version_code}) ok")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
