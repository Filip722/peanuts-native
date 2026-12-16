"""nvn_dirty.c's checks with DM_DIRTY_CHUNK on (engine/gfx/nvn/nvn_dirty.c: a tracked range or a run of 64 pages is skipped when its newest write
generation is not past the stamp) give the same answers as reading every page. The C test writes pages the way a host write does (nvn_dirty_hold unprotects
and stamps them), so it needs no fault handler, and links nvn_dirty.c built as if for Android (as engine/gfx/tests builds its tests on Linux). Needs a Linux
host C compiler; skipped elsewhere."""
from __future__ import annotations

import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CC = next((c for c in (shutil.which("cc"), shutil.which("gcc"), shutil.which("clang")) if c), None)

C_TEST = r"""// nvn_dirty.c's checks with DM_DIRTY_CHUNK on (skip ranges and 64-page chunks by their newest generation) give the same answers as reading every page. Pages are
// written the way a host write is (nvn_dirty_hold unprotects and stamps them), so the test needs no fault handler
#include "nvn_dirty.h"
#include "dm.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

uint64_t plat_abs_time(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
void plat_timebase(plat_timebase_t *tb) { tb->numer = tb->denom = 1; }
void dm_fault_hook_register(int (*fn)(void *addr, int is_write, void *uc)) { (void)fn; }
void dm_fault_explain_register(void (*fn)(void *addr)) { (void)fn; }
void dm_guest_write_prep_register(void (*fn)(void *addr, size_t len)) { (void)fn; }
module_t *g_mod;
int g_nmod;
module_t *module_of(const void *p) { (void)p; return NULL; }

static int g_skip;
int vka_dirty_chunk_skip(void) { return g_skip; }

static int g_fail;
#define EXPECT(name, want, got) do { \
    long long want_ = (long long)(want), got_ = (long long)(got); \
    if (want_ != got_) { printf("%-60s expected %lld, got %lld ✗\n", name, want_, got_); g_fail++; } \
} while (0)

static void host_write(uint8_t *p, size_t len) { nvn_dirty_hold(p, len); for (size_t i = 0; i < len; i++) p[i]++; nvn_dirty_unhold(); }

// Both answers of both checks for one span, skip off against skip on
static void compare(const void *span, const uint8_t *a, size_t len, uint64_t stamp, const char *what) {
    size_t lo0, hi0, lo1, hi1;
    g_skip = 0; int s0 = nvn_dirty_since_span(span, a, len, stamp), b0 = nvn_dirty_bounds_since(span, a, len, stamp, &lo0, &hi0);
    g_skip = 1; int s1 = nvn_dirty_since_span(span, a, len, stamp), b1 = nvn_dirty_bounds_since(span, a, len, stamp, &lo1, &hi1);
    EXPECT(what, s0, s1);
    EXPECT(what, b0, b1);
    if (b0) { EXPECT(what, lo0, lo1); EXPECT(what, hi0, hi1); }
}

int main(void) {
    size_t pg = (size_t)getpagesize(), npg = 300, len = npg * pg;   // 5 chunks, the last one partial
    uint8_t *m = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (m == MAP_FAILED) { perror("mmap"); return 2; }
    nvn_dirty_add_range(m, len);
    const void *span = nvn_dirty_span(m, len);
    EXPECT("range tracked", 1, span != NULL);
    nvn_dirty_protect(m, len);
    uint64_t s0 = nvn_dirty_now();

    g_skip = 1;
    EXPECT("nothing written: clean", 0, nvn_dirty_since_span(span, m, len, s0));
    host_write(m + 200 * pg + 5, 10);   // chunk 3
    EXPECT("a write in chunk 3: the whole range is written", 1, nvn_dirty_since_span(span, m, len, s0));
    EXPECT("... chunks 0-2 are not", 0, nvn_dirty_since_span(span, m, 192 * pg, s0));
    EXPECT("... the page after it is not", 0, nvn_dirty_since_span(span, m + 201 * pg, pg, s0));
    size_t lo = 0, hi = 0;
    EXPECT("bounds: found", 1, nvn_dirty_bounds_since(span, m, len, s0, &lo, &hi));
    EXPECT("bounds: from the page", 200 * pg, lo);
    EXPECT("bounds: to its end", 201 * pg, hi);
    uint64_t s1 = nvn_dirty_now();
    EXPECT("a stamp after the write: clean", 0, nvn_dirty_since_span(span, m, len, s1));

    // Random writes and stamps; every check answers the same with skip on as with it off
    srand(12345);
    uint64_t stamps[64]; int ns = 0;
    stamps[ns++] = s0; stamps[ns++] = s1;
    for (int round = 0; round < 400; round++) {
        nvn_dirty_protect(m, len);
        if (rand() % 3) { size_t p = (size_t)rand() % npg, n = 1 + (size_t)rand() % (3 * pg); if (p * pg + n > len) n = len - p * pg; host_write(m + p * pg, n); }
        if (ns < 64 && rand() % 4 == 0) stamps[ns++] = nvn_dirty_now();
        for (int k = 0; k < 8; k++) {
            size_t a = (size_t)rand() % len, n = 1 + (size_t)rand() % (len - a);
            if (rand() % 2) n = n % (70 * pg) + 1;
            if (a + n > len) n = len - a;
            compare(span, m + a, n, stamps[rand() % ns], "random span");
        }
    }

    // A pool registered again over the same memory starts with no written chunk: a stamp after it is clean with skip on
    nvn_dirty_remove_range(m);
    nvn_dirty_add_range(m, len);
    span = nvn_dirty_span(m, len);
    nvn_dirty_protect(m, len);
    uint64_t s2 = nvn_dirty_now();
    g_skip = 1;
    EXPECT("registered again, nothing written: clean", 0, nvn_dirty_since_span(span, m, len, s2));
    EXPECT("... a stamp from before it counts as written", 1, nvn_dirty_since_span(span, m, len, s0));
    host_write(m + 299 * pg, 1);
    EXPECT("... the last page, in the partial chunk, is seen", 1, nvn_dirty_since_span(span, m + 299 * pg, pg, s2));
    compare(span, m, len, s2, "registered again");

    nvn_dirty_remove_range(m);
    munmap(m, len);
    printf("t_dirty_chunk: %s (%d failed)\n", g_fail ? "FAIL" : "ok", g_fail);
    return g_fail != 0;
}
"""


@unittest.skipUnless(CC is not None and sys.platform.startswith("linux"), "needs a Linux host C compiler (mprotect, mmap)")
class TestDirtyChunk(unittest.TestCase):
    def test_chunk_skip_matches_page_reads(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            shutil.copyfile(ROOT / "engine" / "peanuts" / "profile" / "game_profile_generic.h", tmp_dir / "game_profile.h")
            src = tmp_dir / "t_dirty_chunk.c"
            src.write_text(C_TEST, encoding="utf-8")
            exe = tmp_dir / "t_dirty_chunk"
            cmd = [
                CC, "-O1", "-g", "-Wall", "-Wno-unused-function", "-std=gnu11",
                "-D__ANDROID__=1", "-D__aarch64__=1", "-D_ASM_X86_SIGCONTEXT_H", "-include", "stdbool.h", "-D_GNU_SOURCE",
                f"-I{tmp_dir}", f"-I{ROOT / 'engine' / 'peanuts' / 'profile'}", f"-I{ROOT / 'engine' / 'include'}",
                f"-I{ROOT / 'engine' / 'gfx' / 'nvn'}", f"-I{ROOT / 'engine' / 'gfx' / 'nvn' / 'include'}", f"-I{ROOT / 'engine' / 'host'}",
                str(src), str(ROOT / "engine" / "gfx" / "nvn" / "nvn_dirty.c"), "-o", str(exe), "-lpthread", "-lm",
            ]
            comp = subprocess.run(cmd, capture_output=True, text=True, check=False)
            self.assertEqual(comp.returncode, 0, f"compile failed:\n{comp.stdout}\n{comp.stderr}")
            run = subprocess.run([str(exe)], capture_output=True, text=True, check=False)
            self.assertEqual(run.returncode, 0, f"t_dirty_chunk failed:\n{run.stdout}\n{run.stderr}")
            self.assertIn("t_dirty_chunk: ok", run.stdout)


if __name__ == "__main__":
    unittest.main()
