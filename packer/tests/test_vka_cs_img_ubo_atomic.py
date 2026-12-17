# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 davdxpx
"""vka_spv_cs_img_ubo (engine/gfx/vk_android/vka_spvpatch.c): an OpImageTexelPointer (an image atomic's pointer) on a rewritten access chain takes the
scalar image variable in its place and marks the site as written, as an OpLoad and OpImageWrite do. The module is the C host test's CS_IMG_UBO_OK
(engine/host/tests/t_android_spvpatch.c) with one OpImageTexelPointer on its first rewritten chain. Built with the host's C compiler; skipped without one."""
import re
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path
import unittest

REPO = Path(__file__).resolve().parents[2]
SRC = REPO / 'engine/gfx/vk_android/vka_spvpatch.c'
HOST_TEST = REPO / 'engine/host/tests/t_android_spvpatch.c'
MAIN = r'''
#include "vka_spvpatch.h"
#include <stdio.h>
#include <stdlib.h>
/* argv: module; prints the sites' write flags, then the image operand of every OpImageTexelPointer in the output and the output's id bound */
int main(int c, char **v) {
    FILE *f = fopen(v[1], "rb"); fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f);
    uint32_t *w = malloc(n); if (fread(w, 1, n, f) != (size_t)n) return 2; fclose(f);
    uint32_t ub_binds[1] = {1}, ns_binds[1] = {4}; int16_t ub_regs[1] = {3};
    vka_csimg_site sites[8]; int ns = 0; size_t cn = 0; char err[256] = "";
    uint32_t *o = vka_spv_cs_img_ubo(w, n / 4, ub_binds, ub_regs, 1, 0u, ns_binds, 1, (1ull << 0) | (1ull << 1) | (1ull << 4), sites, 8, &ns, &cn, err, sizeof err);
    if (!o) { printf("refused %s\n", err); return 0; }
    for (int k = 0; k < ns; k++) printf("w%d ", sites[k].writes);
    for (size_t i = 5; i < cn; i += o[i] >> 16) if ((o[i] & 0xffff) == 60) printf("tp%u ", o[i + 3]);
    printf("bound%u\n", o[3]); return 0;
}
'''


def fixture():
    text = HOST_TEST.read_text(encoding='utf-8')
    body = re.search(r'CS_IMG_UBO_OK\[\d+\] = \{(.*?)\};', text, re.S).group(1)
    return [int(x, 16) for x in re.findall(r'0x[0-9a-fA-F]+', body)]


def with_texel_pointer(w):
    """The module with OpImageTexelPointer %new on the chain the first OpLoad of a chain reads, just before that load"""
    i = 5
    chains = set()
    while i < len(w):
        op, n = w[i] & 0xffff, w[i] >> 16
        if op == 65 and n == 5: chains.add(w[i + 2])   # OpAccessChain
        if op == 61 and n >= 4 and w[i + 3] in chains:   # OpLoad of a chain
            new, chain = w[3], w[i + 3]
            out = w[:i] + [6 << 16 | 60, w[i + 1], new, chain, w[i + 3], w[i + 3]] + w[i:]
            out[3] += 1
            return out, chain
        i += n
    raise AssertionError('no OpLoad of an access chain in the fixture')


class CsImgUboTexelPointer(unittest.TestCase):
    def test_texel_pointer_takes_the_scalar_image(self):
        cc = shutil.which('cc') or shutil.which('clang') or shutil.which('gcc')
        if not cc: raise unittest.SkipTest('no C compiler')
        w, chain = with_texel_pointer(fixture())
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            (d / 'm.c').write_text(MAIN)
            r = subprocess.run([cc, '-std=c11', '-O1', '-I', str(SRC.parent), str(SRC), str(d / 'm.c'), '-o', str(d / 'ci')], capture_output=True, text=True)
            if r.returncode: raise AssertionError(r.stderr)
            (d / 'in.spv').write_bytes(struct.pack(f'<{len(w)}I', *w))
            out = subprocess.run([str(d / 'ci'), str(d / 'in.spv')], capture_output=True, text=True, check=True).stdout.split()
        self.assertNotIn('refused', out, out)
        tps = [int(x[2:]) for x in out if x.startswith('tp')]
        bound_in = w[3]
        self.assertEqual(len(tps), 1, out)
        self.assertNotEqual(tps[0], chain, 'the texel pointer still names the dropped access chain')
        self.assertEqual(tps[0], bound_in, f'the texel pointer names the first site\'s new scalar image variable: {out}')
        self.assertEqual(out[:2], ['w1', 'w1'], f'both sites are written now: {out}')


if __name__ == '__main__':
    unittest.main()
