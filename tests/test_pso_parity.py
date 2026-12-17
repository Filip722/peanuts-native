# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 davdxpx
"""Parity: rt-pso's rewrites (crates/rt-pso) write the same bytes as their C functions in engine/gfx/vk_android/vka_spvpatch.c, or leave the same
modules alone (dual_src: with the same reason), on small modules of every kind each rewrite tells apart and on the SPIR-V fixtures in tests/fixtures/spvn.
spec_freeze is run for several SpecIds and values. One host program links both (the C file and rt-pso's static library for the host). Skipped without a
host C compiler or cargo."""
from __future__ import annotations

import os
import shutil
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
VKA = ROOT / "engine" / "gfx" / "vk_android"
HOST_CC = next((p for p in (shutil.which(c) for c in ("cc", "clang", "gcc")) if p), None)

MAIN = r'''
#include "vka_spvpatch.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int pn_pso_spec_freeze(const uint32_t *w, size_t nw, uint32_t spec_id, uint32_t value, uint32_t *out, size_t out_cap, size_t *out_nw);
int pn_pso_dual_src(const uint32_t *w, size_t nw, uint32_t *out, size_t out_cap, size_t *out_nw, char *err, size_t errn);
/* argv: module spec_id value (spec_freeze) or module "dual" (dual_src); prints "same", "both none" or what differs */
int main(int c, char **v) {
    FILE *f = fopen(v[1], "rb"); fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f);
    uint32_t *w = malloc(n); if (fread(w, 1, n, f) != (size_t)n) return 2; fclose(f);
    if (c == 3 && !strcmp(v[2], "dual")) {
        char ce[256] = "", re[256] = ""; size_t cn = 0, rn = 0; uint32_t *ro = malloc(n + 16);
        uint32_t *co = vka_spv_dual_src(w, n / 4, &cn, ce, sizeof ce); int r = pn_pso_dual_src(w, n / 4, ro, n / 4 + 4, &rn, re, sizeof re);
        if (!co && r == 0 && !strcmp(ce, re)) { printf("both none: %s\n", ce); return 0; }
        if (co && r == 1 && cn == rn && !memcmp(co, ro, cn * 4)) { puts("same"); return 0; }
        printf("differ: C %s %zu words '%s', Rust %d %zu words '%s'\n", co ? "rewrote" : "none", cn, ce, r, rn, re); return 1;
    }
    uint32_t sid = (uint32_t)strtoul(v[2], 0, 10), val = (uint32_t)strtoul(v[3], 0, 10);
    size_t cn = 0; uint32_t *co = vka_spv_spec_freeze(w, n / 4, sid, val, &cn);
    uint32_t *ro = malloc(n); size_t rn = 0; int r = pn_pso_spec_freeze(w, n / 4, sid, val, ro, n / 4, &rn);
    if (!co && r == 0) { puts("both none"); return 0; }
    if (co && r == 1 && cn == rn && !memcmp(co, ro, cn * 4)) { puts("same"); return 0; }
    printf("differ: C %s %zu words, Rust %d %zu words\n", co ? "rewrote" : "none", cn, r, rn); return 1;
}
'''


def ins(op, *a):
    return [(len(a) + 1) << 16 | op, *a]


def module(builtin=41, spec_op=False, spec_true=False, wide=False, nspec=2):
    """A compute module with a bool (SpecId 0) and a uint (SpecId 3) specialization constant, nspec - 2 more SpecId decorations on the bool,
    the lane variable decorated BuiltIn builtin (none for 0), optionally a spec constant operation or a 64-bit spec constant"""
    main, void, fn, b, u, pin, lane, s0, s1, lbl, s2, x, u64, s3 = 1, 2, 3, 4, 5, 6, 12, 10, 11, 13, 14, 15, 16, 17
    w = ins(17, 1) + ins(17, 61) + ins(17, 11) + ins(14, 0, 1)
    w += ins(15, 5, main, *struct.unpack('<2I', b'main\0\0\0\0'), lane) + ins(16, main, 17, 32, 1, 1)
    w += ins(71, s0, 1, 0) + ins(71, s1, 1, 3)
    for k in range(nspec - 2): w += ins(71, s0, 1, 100 + k)
    if wide: w += ins(71, s3, 1, 5)
    if builtin: w += ins(71, lane, 11, builtin)
    w += ins(19, void) + ins(33, fn, void) + ins(20, b) + ins(21, u, 32, 0) + ins(21, u64, 64, 0) + ins(32, pin, 1, u) + ins(59, pin, lane, 1)
    w += ins(48 if spec_true else 49, b, s0) + ins(50, u, s1, 7)
    if wide: w += ins(50, u64, s3, 1, 2)
    if spec_op: w += ins(52, u, s2, 128, s1, s1)
    w += ins(54, void, main, 0, fn) + ins(248, lbl)
    if builtin: w += ins(61, u, x, lane)
    w += ins(253) + ins(56)
    return struct.pack(f'<{5 + len(w)}I', 0x07230203, 0x00010300, 0, 18, 0, *w)


CASES = {
    'lane': module(), 'eq_mask': module(4416), 'lt_mask': module(4420), 'subgroup_size': module(36), 'no_lane': module(0),
    'spec_op': module(spec_op=True), 'spec_true': module(spec_true=True), 'wide': module(wide=True),
    'sixteen_specs': module(nspec=16), 'seventeen_specs': module(nspec=17),
}
PARAMS = ((0, 0), (0, 1), (3, 9), (5, 4), (42, 1))


def frag(locs=(1,), idx=None, loc0=0, bound=40, cut=False, late=False):
    """A fragment module with Output variables %20 (Location loc0) and %21.. (one per entry of locs), idx an Index decoration on %21; late: the
    Location 1 decoration of %21 comes only after the function"""
    w = ins(17, 1) + ins(14, 0, 1) + ins(71, 20, 30, loc0)
    for k, l in enumerate(locs): w += ins(71, 21 + k, 30, l) if not (late and k == 0) else []
    if idx is not None: w += ins(71, 21, 32, idx)
    w += ins(19, 2) + ins(33, 3, 2) + ins(22, 4, 32) + ins(23, 5, 4, 4) + ins(32, 6, 3, 5) + ins(59, 6, 20, 3)
    for k in range(len(locs)): w += ins(59, 6, 21 + k, 3)
    w += ins(54, 2, 1, 0, 3) + ins(248, 7) + ins(253) + ([5 << 16 | 56] if cut else ins(56))
    if late: w += ins(71, 21, 30, 1)
    return struct.pack(f'<{5 + len(w)}I', 0x07230203, 0x00010300, 0, bound, 0, *w)


DUAL = {
    'one': frag(), 'none_at_1': frag(()), 'two_at_1': frag((1, 1)), 'index_1': frag(idx=1), 'index_0': frag(idx=0),
    'no_loc0': frag(loc0=2), 'empty_bound': frag(bound=0), 'cut': frag(cut=True), 'loc2_and_1': frag((2, 1)),
    'not_spirv': b'\x00' * 24, 'decorated_late': frag(late=True),
}


def host_rt_pso_lib() -> Path:
    cargo = shutil.which("cargo")
    if cargo is None:
        raise unittest.SkipTest("cargo not found: the parity test links rt-pso")
    res = subprocess.run([cargo, "build", "--manifest-path", str(ROOT / "crates" / "Cargo.toml"), "-p", "rt-pso", "--locked"],
                         capture_output=True, text=True, check=False)
    if res.returncode != 0:
        raise AssertionError(f"cargo build -p rt-pso failed:\n{res.stdout}\n{res.stderr}")
    lib = Path(os.environ.get("CARGO_TARGET_DIR") or ROOT / "crates" / "target") / "debug" / "librt_pso.a"
    if not lib.is_file():
        raise AssertionError(f"missing {lib}")
    return lib


@unittest.skipIf(HOST_CC is None, "no host C compiler")
class PsoParity(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        lib = host_rt_pso_lib()
        cls.d = tempfile.TemporaryDirectory()
        d = Path(cls.d.name)
        (d / "main.c").write_text(MAIN)
        cls.exe = d / "parity"
        res = subprocess.run([HOST_CC, "-std=c11", "-O1", "-I", str(VKA), str(d / "main.c"), str(VKA / "vka_spvpatch.c"), str(lib),
                              "-lpthread", "-ldl", "-lm", "-o", str(cls.exe)], capture_output=True, text=True, check=False)
        if res.returncode != 0:
            raise AssertionError(f"host build failed:\n{res.stderr[-3000:]}")

    @classmethod
    def tearDownClass(cls):
        cls.d.cleanup()

    def run_one(self, data: bytes, spec_id: int, value: int) -> str:
        p = Path(self.d.name) / "m.spv"
        p.write_bytes(data)
        r = subprocess.run([str(self.exe), str(p), str(spec_id), str(value)], capture_output=True, text=True, check=False)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return r.stdout.strip()

    def test_small_modules(self):
        rewritten = 0
        for name, data in CASES.items():
            for sid, val in PARAMS:
                with self.subTest(case=name, spec_id=sid, value=val):
                    rewritten += self.run_one(data, sid, val) == "same"
        self.assertGreater(rewritten, 0, "no case was rewritten: the cases test nothing")

    def test_dual_src(self):
        rewritten = 0
        for name, data in DUAL.items():
            with self.subTest(case=name):
                rewritten += self.run_dual(data) == "same"
        for p in sorted((ROOT / "tests" / "fixtures" / "spvn").glob("*.spv")):
            with self.subTest(fixture=p.name):
                self.run_dual(p.read_bytes())
        self.assertGreater(rewritten, 0, "no case was rewritten: the cases test nothing")

    def run_dual(self, data: bytes) -> str:
        p = Path(self.d.name) / "m.spv"
        p.write_bytes(data)
        r = subprocess.run([str(self.exe), str(p), "dual"], capture_output=True, text=True, check=False)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return r.stdout.strip()

    def test_fixtures(self):
        for p in sorted((ROOT / "tests" / "fixtures" / "spvn").glob("*.spv")):
            for sid, val in PARAMS:
                with self.subTest(fixture=p.name, spec_id=sid, value=val):
                    self.run_one(p.read_bytes(), sid, val)


if __name__ == "__main__":
    unittest.main()
