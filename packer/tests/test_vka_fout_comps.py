# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 davdxpx
"""vka_spv_fout_comps (engine/gfx/vk_android/vka_spvpatch.c): the components a pixel shader's colour outputs write. A module whose outputs carry a Component
decoration (SPIR-V Decoration 31) is not read (-1: the caller masks nothing more), and the same module without it is (z and w of location 0). Built with the
host's C compiler; skipped without one."""
import shutil
import subprocess
import tempfile
from pathlib import Path
import unittest

REPO = Path(__file__).resolve().parents[2]
SRC = REPO / 'engine/gfx/vk_android/vka_spvpatch.c'
MAIN = r'''
#include "vka_spvpatch.h"
#include <stdio.h>
#include <string.h>
/* ids: 1 float, 2 vec4, 3 ptr Output vec4, 4 ptr Output float, 5 int, 6 const 2, 7 const 3, 8 the output, 9 / 10 chains, 11 const 1.0, 12 void, 13 fn type,
   14 fn, 15 label; COMP: an OpDecorate %8 Component 2 after the Location */
#define HEAD 0x07230203, 0x00010000, 0, 16, 0, 4u << 16 | 71, 8, 30, 0
#define BODY 3u << 16 | 22, 1, 32, 4u << 16 | 23, 2, 1, 4, 4u << 16 | 32, 3, 3, 2, 4u << 16 | 32, 4, 3, 1, 4u << 16 | 21, 5, 32, 1, \
    4u << 16 | 43, 5, 6, 2, 4u << 16 | 43, 5, 7, 3, 4u << 16 | 43, 1, 11, 0x3f800000, 4u << 16 | 59, 3, 8, 3, 2u << 16 | 19, 12, 3u << 16 | 33, 13, 12, \
    5u << 16 | 54, 12, 14, 0, 13, 2u << 16 | 248, 15, 5u << 16 | 65, 4, 9, 8, 6, 3u << 16 | 62, 9, 11, 5u << 16 | 65, 4, 10, 8, 7, 3u << 16 | 62, 10, 11, \
    1u << 16 | 253, 1u << 16 | 56
int main(void) {
    static const uint32_t zw[] = {HEAD, BODY}, zwc[] = {HEAD, 4u << 16 | 71, 8, 31, 2, BODY};
    uint8_t m[8]; int a = vka_spv_fout_comps(zw, sizeof zw / 4, m); unsigned ma = m[0];
    int b = vka_spv_fout_comps(zwc, sizeof zwc / 4, m);
    printf("%d %x %d\n", a, ma, b); return 0;
}
'''


class FoutComps(unittest.TestCase):
    def test_component_split_outputs_are_not_read(self):
        cc = shutil.which('cc') or shutil.which('clang') or shutil.which('gcc')
        if not cc: raise unittest.SkipTest('no C compiler')
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / 'm.c').write_text(MAIN)
            r = subprocess.run([cc, '-std=c11', '-O1', '-I', str(SRC.parent), str(SRC), str(Path(d) / 'm.c'), '-o', str(Path(d) / 'fc')], capture_output=True, text=True)
            if r.returncode: raise AssertionError(r.stderr)
            out = subprocess.run([str(Path(d) / 'fc')], capture_output=True, text=True, check=True).stdout.split()
        self.assertEqual(out, ['0', 'c', '-1'], 'z and w of location 0 without Component; not read with Component')


if __name__ == '__main__':
    unittest.main()
