"""DM_VK_GW_ROWS (engine/gfx/vk_android/vka_gwrows.h, used by vka_tex.c upload_gw_rows): the rows of a buffer texture that a done GPU write and the writes still
pending over its storage cover, and the storage bytes those rows take. The C check compares the helpers with a page-by-page model on many random cases.
Needs a host C compiler; skipped without one."""
from __future__ import annotations

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CC = next((c for c in (shutil.which("cc"), shutil.which("gcc"), shutil.which("clang")) if c), None)

C_TEST = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "vka_gwrows.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); fails++; } } while (0)

int main(void) {
    uint64_t lo = UINT64_MAX, hi = 0, off = 0, n = 0; uint32_t r0 = 0, r1 = 0;
    /* storage at 0x1000, 1000 bytes; rows of 64 bytes, 16 rows (the last one 40 bytes of storage) */
    gwr_add(&lo, &hi, 0x1000, 1000, 0x0f00, 0x1000);   /* before it */
    gwr_add(&lo, &hi, 0x1000, 1000, 0x1000 + 1000, 0x2000);   /* after it */
    CHECK(lo == UINT64_MAX && hi == 0);
    CHECK(!gwr_rows(lo, hi, 64, 16, 1000, &r0, &r1, &off, &n));
    gwr_add(&lo, &hi, 0x1000, 1000, 0x1000 + 130, 0x1000 + 140);   /* inside row 2 */
    CHECK(lo == 130 && hi == 140);
    CHECK(gwr_rows(lo, hi, 64, 16, 1000, &r0, &r1, &off, &n) && r0 == 2 && r1 == 3 && off == 128 && n == 64);
    gwr_add(&lo, &hi, 0x1000, 1000, 0x0f00, 0x1000 + 1);   /* reaches in at the start */
    gwr_add(&lo, &hi, 0x1000, 1000, 0x1000 + 990, 0x3000);   /* runs past the end */
    CHECK(lo == 0 && hi == 1000);
    CHECK(gwr_rows(lo, hi, 64, 16, 1000, &r0, &r1, &off, &n) && r0 == 0 && r1 == 16 && off == 0 && n == 1000);
    CHECK(!gwr_rows(5, 10, 0, 16, 1000, &r0, &r1, &off, &n));   /* no pitch */
    CHECK(gwr_rows(960, 1000, 64, 15, 1000, &r0, &r1, &off, &n) == 0);   /* the image has fewer rows than the storage */

    /* random writes against a byte model: the rows cover every written byte of the storage, start and end on rows, and take only storage bytes */
    srand(7);
    for (int round = 0; round < 20000; round++) {
        uint64_t a = 0x10000 + (uint64_t)(rand() % 4096), size = 1 + (uint64_t)(rand() % 5000), pitch = 1 + (uint64_t)(rand() % 300);
        uint32_t rows = (uint32_t)((size + pitch - 1) / pitch);
        static uint8_t hit[5000]; for (uint64_t i = 0; i < size; i++) hit[i] = 0;
        lo = UINT64_MAX; hi = 0; int any = 0;
        for (int k = rand() % 4; k >= 0; k--) {
            uint64_t wlo = a - 3000 + (uint64_t)(rand() % 12000), whi = wlo + (uint64_t)(rand() % 2000);
            gwr_add(&lo, &hi, a, size, wlo, whi);
            for (uint64_t x = wlo; x < whi; x++) if (x >= a && x < a + size) { hit[x - a] = 1; any = 1; }
        }
        int got = gwr_rows(lo, hi, pitch, rows, size, &r0, &r1, &off, &n);
        CHECK(got == any);
        if (!got) continue;
        CHECK(off == (uint64_t)r0 * pitch && off + n <= size && r1 <= rows && r0 < r1);
        CHECK(off + n == ((uint64_t)r1 * pitch < size ? (uint64_t)r1 * pitch : size));
        for (uint64_t i = 0; i < size; i++) if (hit[i]) CHECK(i >= off && i < off + n);
        CHECK(hit[lo] && hit[hi - 1]);
    }
    printf("gw_rows: %s (%d failed)\n", fails ? "FAIL" : "ok", fails);
    return fails != 0;
}
"""


@unittest.skipUnless(CC is not None, "No host C compiler installed")
class TestGwRows(unittest.TestCase):
    def test_rows_cover_the_writes(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            src = tmp_dir / "gw_rows.c"
            src.write_text(C_TEST, encoding="utf-8")
            exe = tmp_dir / "gw_rows"
            cmd = [CC, "-O2", "-Wall", "-Wextra", "-std=c11", f"-I{ROOT / 'engine' / 'gfx' / 'vk_android'}", str(src), "-o", str(exe)]
            comp = subprocess.run(cmd, capture_output=True, text=True, check=False)
            self.assertEqual(comp.returncode, 0, f"compile failed:\n{comp.stdout}\n{comp.stderr}")
            run = subprocess.run([str(exe)], capture_output=True, text=True, check=False)
            self.assertEqual(run.returncode, 0, f"gw_rows failed:\n{run.stdout}\n{run.stderr}")
            self.assertIn("gw_rows: ok", run.stdout)


if __name__ == "__main__":
    unittest.main()
