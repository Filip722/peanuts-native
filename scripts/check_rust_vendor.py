#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 davdxpx
"""Whether crates/ stays vendorable as the repository's rules want it (third_party/rust-vendor, scripts/rust_vendor.py upstream): cargo vendor
copies the dependencies crates/Cargo.lock names into a temporary folder (from cargo's cache; CARGO_NET_OFFLINE as the gate sets it), leaves out binary test data under tests/
and benches/ as rust_vendor.py does, and then every other file with a NUL byte in its first 8 KiB fails unless KNOWN_BINARIES names it, every
crate needs a licence file (its own or one of a crate of the same repository) unless KNOWN_NO_LICENCE names it, and the folder stays under
SIZE_CEILING_MB. KNOWN_BINARIES, KNOWN_NO_LICENCE and SIZE_CEILING_MB only go down: a dependency that brings more is a change to argue for, not to wave through.
  check_rust_vendor.py           exit 1 listing what fails; prints the crate count, the size and the largest crates"""
from __future__ import annotations

import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SIZE_CEILING_MB = 90
KNOWN_BINARIES = {   # vendored file (the version left out of the folder name, so another version of the crate with it passes too) -> why it is there
    "capstone/test-inputs/x86_64.bin_ls.bin": "capstone's example input; the rewriter's disassembler (crates/rewriter)",
    "capstone-sys/capstone/bindings/vb6/screenshot.png": "capstone's VB6 binding screenshot; the rewriter's disassembler",
    "ed25519-dalek/docs/assets/ed25519-malleability.png": "a documentation picture of the .pnk signature crate",
    "libmimalloc-sys/c_src/mimalloc/v2/src/prim/windows/etw.man": "mimalloc's Windows event manifest (UTF-16); the pack library's allocator",
    "libmimalloc-sys/c_src/mimalloc/v3/src/prim/windows/etw.man": "the same for mimalloc 3",
}
KNOWN_NO_LICENCE = {   # crate (unversioned) -> why it has no licence file yet
    "pnk": "the .pnk crates come from github.com/davdxpx/pnk-crates, which has no licence file yet",
    "pnk-format": "the same repository",
    "pnk-patchops": "the same repository",
    "pnk-profile": "the same repository",
}


def has_licence(crate: Path) -> bool:
    return any(re.match(r"(LICEN[CS]E|COPYING|UNLICENSE)", f.name, re.I) for f in crate.iterdir())


def repository(crate: Path) -> str | None:
    """repository = of the [package] table only (cargo writes it normalized), as rust_vendor.py reads it"""
    text = (crate / "Cargo.toml").read_text(encoding="utf-8", errors="replace")
    package = text.split("\n[package]\n", 1)[-1].split("\n[", 1)[0]
    m = re.search(r'(?m)^repository = "([^"]*)"$', package)
    return m.group(1) if m else None


def unversioned(name: str) -> str:
    return re.sub(r"-\d+\.\d+\.\d+.*$", "", name)


def faults(vendor: Path) -> tuple[list[str], list[tuple[int, str]]]:
    crates = sorted(p for p in vendor.iterdir() if p.is_dir())
    out, sizes, seen = [], [], set()
    for c in crates:
        size = 0
        for f in (p for p in c.rglob("*") if p.is_file()):
            size += f.stat().st_size
            rel = f.relative_to(c).as_posix()
            if rel.split("/", 1)[0] in ("tests", "benches") or f.name == ".cargo-checksum.json":
                continue
            with open(f, "rb") as h:
                if b"\0" not in h.read(8192):
                    continue
            key = f"{unversioned(c.name)}/{rel}"
            seen.add(key)
            if key not in KNOWN_BINARIES:
                out.append(f"{c.name}/{rel}: a binary file the repository would carry")
        sizes.append((size, c.name))
        if not has_licence(c) and not any(o != c and repository(o) and repository(o) == repository(c) and has_licence(o) for o in crates):
            seen.add(unversioned(c.name))
            if unversioned(c.name) not in KNOWN_NO_LICENCE:
                out.append(f"{c.name}: no licence file, nor has a crate of its repository")
    for gone in sorted(set(KNOWN_BINARIES) - seen):
        out.append(f"{gone}: no longer vendored, or no longer binary; take it out of KNOWN_BINARIES")
    for gone in sorted(set(KNOWN_NO_LICENCE) - seen):
        out.append(f"{gone}: has a licence file now, or is gone; take it out of KNOWN_NO_LICENCE")
    total = sum(s for s, _ in sizes) / 2**20   # MiB, every file cargo vendor writes (the binary test data rust_vendor.py leaves out too)
    if total > SIZE_CEILING_MB:
        out.append(f"the vendored dependencies are {total:.1f} MiB, over SIZE_CEILING_MB = {SIZE_CEILING_MB}")
    return out, sizes


def main() -> int:
    with tempfile.TemporaryDirectory() as td:
        vendor = Path(td) / "vendor"
        r = subprocess.run(["cargo", "vendor", "--locked", "--versioned-dirs", "--manifest-path", str(ROOT / "crates" / "Cargo.toml"), str(vendor)],
                           capture_output=True, text=True, encoding="utf-8", errors="replace")
        if r.returncode != 0:
            print("check_rust_vendor: cargo vendor failed (offline, it needs every platform's crates in cargo's cache: run cargo fetch --manifest-path"
                  " crates/Cargo.toml once with the network):\n" + r.stderr[-2000:], file=sys.stderr)
            return 1
        bad, sizes = faults(vendor)
    largest = ", ".join(f"{n} {s / 2**20:.0f} MiB" for s, n in sorted(sizes, reverse=True)[:3])
    for b in bad:
        print("check_rust_vendor: " + b, file=sys.stderr)
    print(f"check_rust_vendor: {'FAILED' if bad else 'ok'} ({len(sizes)} crates, {sum(s for s, _ in sizes) / 2**20:.1f} MiB; largest {largest};"
          f" {len(KNOWN_BINARIES)} known binaries)")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
