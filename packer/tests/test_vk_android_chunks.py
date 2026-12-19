"""When a Vulkan timestamp slot is reused, the old pair is no evidence that a new part finished."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

SOURCE = Path(__file__).resolve().parents[2] / 'engine/gfx/vk_android/vka_exec.c'

# Compile the actual parts_peek and chunk_check with one slot, one render pass and a controllable query result.
BEFORE = r"""
#include <assert.h>
#include <stdint.h>
#include <stdatomic.h>
#include <string.h>
#define NSLOT 1
#define NCHUNK 8
#define VKA_CHUNK_PASS_DEFAULT 150
#define VKA_ENV(key, fallback) (!strcmp(key, "DM_VK_CHUNK_PASS_DEFER") ? enabled : (fallback))
#define VLOG(...) ((void)0)
#define vka_gp_split() 0
#define vka_rp_split_ok(...) natural
#define vka_rp_open_for(...) 1
#define vka_rp_depth(...) 0
#define vka_rp_end() ((void)0)
#define chunk() (++cuts)
static unsigned cuts, g_nx, g_part_seen, g_slot_i = 1, g_slot_parts[] = {3};
static int enabled = 1, natural, g_cb = 1, g_chunk_draws, g_part_probe = 1, g_slot_ts[] = {1};
static uint64_t g_stat_draws = 150, g_next_split_probe, g_chunk_d0, vka_n_rp;
static _Atomic unsigned g_parts_submitted[] = {2};
static struct { uint64_t top, bottom; int valid; } g_retired_part[] = {{10, 20, 1}};
static double g_ts_ns = 1;
static uint64_t pair[] = {10, 20};
static int result(uint64_t *t) {
    if (g_part_seen) return 1;
    memcpy(t, pair, sizeof pair);
    return 0;
}
static struct { int (*read)(uint64_t *); } qf = {result};
#define get(dev, pool, start, n, size, t, stride, flags) read(t)
"""

AFTER = r"""
int main(void) {
    chunk_check();  // stale queries, two unfinished submissions: try again in one batch
    assert(!g_part_seen && !cuts && g_next_split_probe == 300);
    pair[1] = 21;
    g_stat_draws = 299;
    chunk_check();
    assert(!g_part_seen && !cuts);
    g_stat_draws++;
    chunk_check();  // fresh first pair, only one still pending
    assert(g_part_seen == 1 && cuts == 1);

    g_part_seen = 0; pair[1] = 20;
    enabled = 0;
    chunk_check();
    assert(cuts == 2);
    enabled = 1; natural = 1; g_chunk_draws = 150;
    chunk_check();
    assert(cuts == 3);
}
"""


class PassSplits(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
    def test_in_pass_split(self):
        src = SOURCE.read_text()
        parts = src[src.index('static void parts_peek('):].split('\n}', 1)[0] + '\n}\n'
        check = src[src.index('static inline void chunk_check('):].split('\n}', 1)[0] + '\n}\n'
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'chunks'
            subprocess.run(['cc', '-std=c11', '-x', 'c', '-', '-o', exe],
                           input=BEFORE + parts + check + AFTER, text=True, check=True)
            subprocess.run([exe], check=True, cwd=tmp)


if __name__ == '__main__':
    unittest.main()
