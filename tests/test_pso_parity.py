# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 davdxpx
"""Parity: rt-pso's rewrites (crates/rt-pso) write the same bytes as their C functions in engine/gfx/vk_android/vka_spvpatch.c, or leave the same
modules alone (dual_src: with the same reason; fout_comps: the same masks; precise_depth: the same decorations; vin_retype: with the same reason; subgroup_rows and has_cap: the same answer), on small modules of every kind each rewrite tells apart and on the SPIR-V fixtures in tests/fixtures/spvn.
spec_freeze is run for several SpecIds and values. One host program links both (the C file and the Rust core's static library for the host, librt_host.a, which holds rt-pso). Skipped without a
host C compiler or cargo."""
from __future__ import annotations

import os
import re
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
int pn_pso_fout_comps(const uint32_t *w, size_t nw, uint8_t *comp);
int pn_pso_precise_depth(const uint32_t *w, size_t nw, uint32_t *out, size_t out_cap, size_t *out_nw);
int pn_pso_pool_fb(const uint32_t *w, size_t nw, uint32_t set, uint32_t tex_binding, uint32_t fb_set, uint32_t fb_binding, uint32_t flags,
                   uint32_t alpha_spec, uint32_t *out, size_t out_cap, size_t *out_nw, int *sites, int *early, char *err, size_t errn);
int pn_pso_has_cap(const uint32_t *w, size_t nw, uint32_t cap);
int pn_pso_subgroup_rows(const uint32_t *w, size_t nw);
int pn_pso_vin_retype(const uint32_t *w, size_t nw, uint32_t umask, uint32_t smask, uint32_t *out, size_t out_cap, size_t *out_nw, char *err, size_t errn);
/* argv: module spec_id value (spec_freeze), module "dual" (dual_src), "comps" (fout_comps), "depth" (precise_depth), "rows" (subgroup_rows), "cap" cap (has_cap) or module "vin" umask smask (vin_retype); prints "same", "both none" or what differs */
int main(int c, char **v) {
    FILE *f = fopen(v[1], "rb"); fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f);
    uint32_t *w = malloc(n); if (fread(w, 1, n, f) != (size_t)n) return 2; fclose(f);
    if (c == 4 && !strcmp(v[2], "pfb")) {
        unsigned fl = (unsigned)strtoul(v[3], NULL, 0);
        size_t cn = 0, rn = 0; int cs = -1, ce = -1, rs = -1, re = -1; char cerr[200], rerr[200];
        uint32_t *co = vka_spv_pool_fb(w, n / 4, 1, 0, 2, 0, fl, 1, &cn, &cs, &ce, cerr, sizeof cerr);
        int rr = pn_pso_pool_fb(w, n / 4, 1, 0, 2, 0, fl, 1, NULL, 0, &rn, &rs, &re, rerr, sizeof rerr);
        uint32_t *ro = NULL;
        if (rr == -2) { ro = malloc(rn * 4 + 4); rr = pn_pso_pool_fb(w, n / 4, 1, 0, 2, 0, fl, 1, ro, rn, &rn, &rs, &re, rerr, sizeof rerr); }
        int same;
        if (co) same = rr == 1 && rn == cn && !memcmp(co, ro, cn * 4) && rs == cs && re == ce;
        else same = rr != 1 && !strcmp(cerr, rerr) && (rr == 0) == !cerr[0];
        if (same) printf("same %s %d %d\n", co ? "rewritten" : cerr[0] ? "refused" : "none", cs, ce);
        else printf("differ: C %s (%zu words, %d %d, \"%s\"), Rust %d (%zu words, %d %d, \"%s\")\n", co ? "rewritten" : "NULL", cn, cs, ce, cerr, rr, rn, rs, re, rerr);
        free(co); free(ro); return !same;
    }
    if (c == 4 && !strcmp(v[2], "cap")) {
        uint32_t cap = (uint32_t)strtoul(v[3], NULL, 0);
        int cr = vka_spv_has_cap(w, n / 4, cap), rr = pn_pso_has_cap(w, n / 4, cap);
        if (cr == rr) { printf("same %d\n", cr); return 0; }
        printf("differ: C %d, Rust %d\n", cr, rr); return 1;
    }
    if (c == 3 && !strcmp(v[2], "rows")) {
        int cr = vka_spv_subgroup_rows(w, n / 4), rr = pn_pso_subgroup_rows(w, n / 4);
        if (cr == rr) { printf("same %d\n", cr); return 0; }
        printf("differ: C %d, Rust %d\n", cr, rr); return 1;
    }
    if (c == 5 && !strcmp(v[2], "vin")) {
        uint32_t um = (uint32_t)strtoul(v[3], 0, 0), sm = (uint32_t)strtoul(v[4], 0, 0);
        char ce[256] = "", re[256] = ""; size_t cn = 0, rn = 0; uint32_t *co = vka_spv_vin_retype(w, n / 4, um, sm, &cn, ce, sizeof ce);
        int r = pn_pso_vin_retype(w, n / 4, um, sm, NULL, 0, &rn, re, sizeof re); uint32_t *ro = r == -2 ? malloc(rn * 4) : NULL;
        if (ro) r = pn_pso_vin_retype(w, n / 4, um, sm, ro, rn, &rn, re, sizeof re);
        if (!co && r == 0 && !strcmp(ce, re)) { printf("both none: %s\n", ce); return 0; }
        if (co && r == 1 && cn == rn && !memcmp(co, ro, cn * 4)) { printf("same +%zu\n", cn - n / 4); return 0; }
        printf("differ: C %s %zu words '%s', Rust %d %zu words '%s'\n", co ? "rewrote" : "none", cn, ce, r, rn, re); return 1;
    }
    if (c == 3 && !strcmp(v[2], "depth")) {
        size_t cn = 0, rn = 0; uint32_t *co = vka_spv_precise_depth(w, n / 4, &cn);
        int r = pn_pso_precise_depth(w, n / 4, NULL, 0, &rn); uint32_t *ro = r == -2 ? malloc(rn * 4) : NULL;
        if (ro) r = pn_pso_precise_depth(w, n / 4, ro, rn, &rn);
        if (!co && r == 0) { puts("both none"); return 0; }
        if (co && r == 1 && cn == rn && !memcmp(co, ro, cn * 4)) { printf("same +%zu\n", cn - n / 4); return 0; }
        printf("differ: C %s %zu words, Rust %d %zu words\n", co ? "rewrote" : "none", cn, r, rn); return 1;
    }
    if (c == 3 && !strcmp(v[2], "comps")) {
        uint8_t cm[8], rm[8]; int cr = vka_spv_fout_comps(w, n / 4, cm), rr = pn_pso_fout_comps(w, n / 4, rm);
        if (cr == rr && (cr || !memcmp(cm, rm, 8))) { printf(cr ? "both none\n" : "same %02x%02x\n", cm[0], cm[1]); return 0; }   /* (on -1 the caller takes the full mask) */
        printf("differ: C %d %02x%02x, Rust %d %02x%02x\n", cr, cm[0], cm[1], rr, rm[0], rm[1]); return 1;
    }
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


def pixel(stores=(), whole=False, component=False, init=False, comps=4, var_index=False, two=False, late_loc=False):
    """A pixel module with a float vector Output of comps components at Location 0 (%8) and, with two, an int one at Location 1 (%9); stores: chain index
    constants into %8 (6 = 2, 7 = 3, 16 = 9 out of range), var_index a chain with a non-constant index, whole a store of the whole variable, init an
    initializer, component a Component 2 decoration on %8"""
    w = ins(71, 8, 30, 0) + (ins(71, 9, 30, 1) if two else []) + (ins(71, 8, 31, 2) if component else [])
    w += ins(22, 1, 32) + ins(23, 2, 1, comps) + ins(32, 3, 3, 2) + ins(32, 4, 3, 1) + ins(21, 5, 32, 1) + ins(23, 17, 5, 2) + ins(32, 18, 3, 17)
    w += ins(43, 5, 6, 2) + ins(43, 5, 7, 3) + ins(43, 5, 16, 9) + ins(43, 1, 11, 0x3f800000) + ins(46, 2, 19)
    w += ins(59, 3, 8, 3, 19) if init else ins(59, 3, 8, 3)
    if two: w += ins(59, 18, 9, 3)
    w += ins(19, 12) + ins(33, 13, 12) + ins(54, 12, 14, 0, 13) + ins(248, 15) + ins(61, 5, 21, 6)
    for k, c in enumerate(stores): w += ins(65, 4, 30 + k, 8, c) + ins(62, 30 + k, 11)
    if var_index: w += ins(65, 4, 40, 8, 21) + ins(62, 40, 11)
    if whole: w += ins(62, 8, 19)
    if two: w += ins(62, 9, 19)
    w += ins(253) + ins(56)
    if late_loc: w += ins(71, 8, 30, 12)   # a second Location on %8, 12, after its variable
    return struct.pack(f'<{5 + len(w)}I', 0x07230203, 0x00010000, 0, 48, 0, *w)


FOUT = {
    'z_w': pixel((6, 7)), 'z': pixel((6,)), 'whole': pixel(whole=True), 'init': pixel(init=True), 'vec3_out_of_range': pixel((16,), comps=3),
    'var_index': pixel(var_index=True), 'two_outputs': pixel((6,), two=True), 'component': pixel((6,), component=True), 'none': pixel(),
    'not_spirv': b'\x00' * 24, 'late_location': pixel((6,), late_loc=True),
}
FOUT_EXPECTED = {'z_w': 'same 0c00', 'z': 'same 0400', 'whole': 'same 0f00', 'init': 'same 0f00', 'vec3_out_of_range': 'same 0700', 'var_index': 'same 0f00',
                 'two_outputs': 'same 0403', 'none': 'same 0000', 'component': 'both none', 'not_spirv': 'both none', 'late_location': 'same 0000'}


def depth_from_host_test():
    """The precise_depth module of engine/host/tests/t_android_spvpatch.c (depth = fma(product, k, product) + k, a precise product, a colour sum)"""
    text = (ROOT / "engine" / "host" / "tests" / "t_android_spvpatch.c").read_text(encoding="utf-8")
    body = re.search(r'static const uint32_t shader\[\] = \{(.*?)\};', text, re.S).group(1)
    return struct.pack(f'<{len(re.findall(r"0x[0-9a-fA-F]+", body))}I', *[int(x, 16) for x in re.findall(r'0x[0-9a-fA-F]+', body)])


def depth(precise=(), no_depth=False, store_twice=False):
    """A pixel module storing to FragDepth (%3): %20 = FDiv(a, b), %21 = FNegate %20, %22 = OpSelect(c, %21, %20), a branch, %23 = OpPhi(%22, %21),
    %24 = FMul(%23, %23), stored; ids in precise carry NoContraction already"""
    w = ins(17, 1) + ins(14, 0, 1) + ins(15, 4, 2, *struct.unpack('<2I', b'main\0\0\0\0'), 3) + ins(16, 2, 7)
    if not no_depth: w += ins(71, 3, 11, 22)
    for p in precise: w += ins(71, p, 42)
    w += ins(19, 5) + ins(33, 6, 5) + ins(22, 7, 32) + ins(20, 8) + ins(32, 9, 3, 7) + ins(59, 9, 3, 3)
    w += ins(43, 7, 10, 0x3f000000) + ins(43, 7, 11, 0x40000000) + ins(41, 8, 12)
    w += ins(54, 5, 2, 0, 6) + ins(248, 13) + ins(136, 7, 20, 10, 11) + ins(127, 7, 21, 20) + ins(169, 7, 22, 12, 21, 20) + ins(249, 14) + ins(248, 14)
    w += ins(245, 7, 23, 22, 13, 21, 14) + ins(133, 7, 24, 23, 23) + ins(62, 3, 24)
    if store_twice: w += ins(129, 7, 25, 10, 11) + ins(62, 3, 25)
    w += ins(253) + ins(56)
    return struct.pack(f'<{5 + len(w)}I', 0x07230203, 0x00010000, 0, 30, 0, *w)


def selftest_modules():
    """The SPIR-V modules of engine/gfx/vk_android/vka_selftest_spv.h by name"""
    text = (ROOT / "engine" / "gfx" / "vk_android" / "vka_selftest_spv.h").read_text(encoding="utf-8")
    out = {}
    for name, body in re.findall(r'static const uint32_t (SPV_\w+)\[\d+\] = \{(.*?)\};', text, re.S):
        words = [int(x, 16) for x in re.findall(r'0x[0-9a-fA-F]+', body)]
        out[name] = struct.pack(f'<{len(words)}I', *words)
    return out


def vert(chain=None, call=False, switch64=False, extra_loc=None):
    """A vertex module with vec4 float Inputs %20 (Location 0) and %21 (Location 1, or extra_loc) read by OpLoad; chain: an access chain into %20 with
    these index ids (one: a component), call: %20 passed to a function, switch64: an OpSwitch on a 64-bit constant whose case literal's high word is 20"""
    w = ins(17, 1) + ins(17, 11) + ins(14, 0, 1) + ins(15, 0, 2, *struct.unpack('<2I', b'main\0\0\0\0'), 20, 21)
    w += ins(71, 20, 30, 0) + ins(71, 21, 30, 1 if extra_loc is None else extra_loc)
    w += ins(19, 3) + ins(33, 4, 3) + ins(22, 5, 32) + ins(23, 6, 5, 4) + ins(32, 7, 1, 6) + ins(32, 8, 1, 5) + ins(21, 9, 32, 0) + ins(21, 10, 64, 0)
    w += ins(43, 9, 11, 2) + ins(43, 10, 12, 7, 0) + ins(33, 13, 3, 7)
    w += ins(59, 7, 20, 1) + ins(59, 7, 21, 1)
    if call: w += ins(54, 3, 14, 0, 13) + ins(55, 7, 15) + ins(248, 16) + ins(253) + ins(56)
    w += ins(54, 3, 2, 0, 4) + ins(248, 17) + ins(61, 6, 22, 20) + ins(61, 6, 23, 21)
    if chain is not None: w += ins(65, 8, 24, 20, *chain) + ins(61, 5, 25, 24)
    if call: w += ins(57, 3, 26, 14, 20)
    if switch64: w += ins(251, 12, 18, 7, 20, 19) + ins(248, 18) + ins(249, 19) + ins(248, 19)   # 20 in the literal's high word: an id only if read as 1 word
    w += ins(253) + ins(56)
    return struct.pack(f'<{5 + len(w)}I', 0x07230203, 0x00010300, 0, 40, 0, *w)


def host_rt_pso_lib() -> Path:
    cargo = shutil.which("cargo")
    if cargo is None:
        raise unittest.SkipTest("cargo not found: the parity test links rt-pso (in rt-host)")
    res = subprocess.run([cargo, "build", "--manifest-path", str(ROOT / "crates" / "Cargo.toml"), "-p", "rt-host", "--locked"],
                         capture_output=True, text=True, check=False)
    if res.returncode != 0:
        raise AssertionError(f"cargo build -p rt-host failed:\n{res.stdout}\n{res.stderr}")
    lib = Path(os.environ.get("CARGO_TARGET_DIR") or ROOT / "crates" / "target") / "debug" / "librt_host.a"   # rt-pso in the Rust core's one static library (crates/rt-host)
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

    def test_fout_comps(self):
        cases = dict(FOUT)
        cases.update({p.name: p.read_bytes() for p in sorted((ROOT / "tests" / "fixtures" / "spvn").glob("*.ps.spv"))})
        for name, data in cases.items():
            with self.subTest(case=name):
                got = self.run_mode(data, "comps")
                if name in FOUT_EXPECTED: self.assertEqual(got, FOUT_EXPECTED[name])

    def test_precise_depth(self):
        host = depth_from_host_test()
        cases = {'host_test': (host, 'same +6'), 'chain': (depth(), 'same +6'), 'chain_div_precise': (depth(precise=(20,)), 'same +3'),
                 'all_precise': (depth(precise=(20, 24)), 'both none'), 'two_stores': (depth(store_twice=True), 'same +9'),
                 'no_depth': (depth(no_depth=True), 'both none'), 'not_spirv': (b'\x00' * 24, 'both none')}
        for name, (data, want) in cases.items():
            with self.subTest(case=name):
                self.assertEqual(self.run_mode(data, "depth"), want)
        for p in sorted((ROOT / "tests" / "fixtures" / "spvn").glob("*.spv")):
            with self.subTest(fixture=p.name):
                self.run_mode(p.read_bytes(), "depth")

    def test_pool_fb(self):
        """The texture pool's read feedback: the pool-reading pixel shaders of the C tests rewritten (with and without early tests), and
        modules that read no pool, with and without vertex-pipeline stores"""
        text = (ROOT / "engine" / "host" / "tests" / "t_android_spvpatch.c").read_text(encoding="utf-8")
        mods = {}
        for name, body in re.findall(r'static const uint32_t (SPV_PFB_\w+)\[\d*\] = \{(.*?)\};', text, re.S):
            words = [int(x, 16) for x in re.findall(r'0x[0-9a-fA-F]+', body)]
            mods[name] = struct.pack(f'<{len(words)}I', *words)
        self.assertEqual(sorted(mods), ["SPV_PFB_DISCARD", "SPV_PFB_FRAG"])
        for name, data in mods.items():
            for fl in ("0", "1", "2", "3"):
                with self.subTest(module=name, flags=fl):
                    self.assertTrue(self.run_mode(data, "pfb", fl).startswith("same rewritten"))
        cut = mods["SPV_PFB_FRAG"][: len(mods["SPV_PFB_FRAG"]) // 2]
        with self.subTest(case="cut in half"):
            self.assertTrue(self.run_mode(cut, "pfb", "2").startswith("same"))
        others = dict(selftest_modules())
        others.update({p.name: p.read_bytes() for p in sorted((ROOT / "tests" / "fixtures" / "spvn").glob("*.spv"))})
        for name, data in others.items():
            for fl in ("2", "3"):
                with self.subTest(module=name, flags=fl):
                    self.run_mode(data, "pfb", fl)

    def test_has_cap(self):
        def caps(*rest):
            return struct.pack(f'<{5 + len(rest)}I', 0x07230203, 0x00010300, 0, 20, 0, *rest)
        cap = (2 << 16) | 17
        cases = {'found': (caps(cap, 1, cap, 57), '57', 'same 1'), 'absent': (caps(cap, 1), '57', 'same 0'),
                 'cut_off': (caps(cap), '1', 'same 0'), 'after_other': (caps((3 << 16) | 14, 0, 1, cap, 57), '57', 'same 0'),
                 'zero_length': (caps(cap, 1, 17, cap, 57), '57', 'same 0')}
        for name, (data, c, want) in cases.items():
            with self.subTest(case=name):
                self.assertEqual(self.run_mode(data, "cap", c), want)
        modules = dict(selftest_modules())
        modules.update({p.name: p.read_bytes() for p in sorted((ROOT / "tests" / "fixtures" / "spvn").glob("*.spv"))})
        for name, data in modules.items():
            for c in ("1", "2", "57"):
                with self.subTest(module=name, cap=c):
                    self.run_mode(data, "cap", c)

    def test_subgroup_rows(self):
        def deco(bi, after_fn=False):
            d, f = ins(71, 9, 11, bi), ins(54, 2, 1, 0, 3)
            w = (f + d) if after_fn else (d + f)
            return struct.pack(f'<{5 + len(w)}I', 0x07230203, 0x00010300, 0, 20, 0, *w)
        cases = {'num_subgroups': (deco(38), 'same 1'), 'subgroup_id': (deco(40), 'same 1'), 'lane': (deco(41), 'same 0'),
                 'after_function': (deco(38, True), 'same 0'), 'not_spirv': (b'\x00' * 24, 'same 0')}
        for name, (data, want) in cases.items():
            with self.subTest(case=name):
                self.assertEqual(self.run_mode(data, "rows"), want)
        modules = dict(selftest_modules())
        modules.update({p.name: p.read_bytes() for p in sorted((ROOT / "tests" / "fixtures" / "spvn").glob("*.spv"))})
        for name, data in modules.items():
            with self.subTest(module=name):
                self.run_mode(data, "rows")

    def test_vin_retype(self):
        st = selftest_modules()
        masks = ((1, 2), (1, 0), (0, 2), (3, 0), (2, 1), (4, 0), (1, 1), (0, 0), (1 | 1 << 16, 2), (1, 2 | 2 << 16), (1 | 4 << 16, 0), (0xffff, 0))
        cases = {('tri', m): st["SPV_TRI_VERT"] for m in masks}
        cases.update({('frag', m): st["SPV_TRI_FRAG"] for m in ((1, 0), (2, 0))})
        cases.update({(n, (1, 2)): d for n, d in (('plain', vert()), ('component', vert(chain=(11,))), ('vector_chain', vert(chain=())),
                                                     ('deep_chain', vert(chain=(11, 11))), ('call', vert(call=True)), ('switch64', vert(switch64=True)),
                                                     ('loc5', vert(extra_loc=5)), ('not_spirv', b'\x00' * 24))})
        cases.update({(p.name, m): p.read_bytes() for p in sorted((ROOT / "tests" / "fixtures" / "spvn").glob("*.vs.spv")) for m in ((1, 0), (1, 2), (3, 0))})
        rewritten = 0
        for (name, (um, sm)), data in cases.items():
            with self.subTest(case=name, umask=hex(um), smask=hex(sm)):
                p = Path(self.d.name) / "m.spv"
                p.write_bytes(data)
                r = subprocess.run([str(self.exe), str(p), "vin", str(um), str(sm)], capture_output=True, text=True, check=False)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                rewritten += r.stdout.startswith("same")
        self.assertGreater(rewritten, 3, "too few cases were rewritten")

    def run_mode(self, data: bytes, mode: str, *args: str) -> str:
        p = Path(self.d.name) / "m.spv"
        p.write_bytes(data)
        r = subprocess.run([str(self.exe), str(p), mode, *args], capture_output=True, text=True, check=False)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return r.stdout.strip()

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
