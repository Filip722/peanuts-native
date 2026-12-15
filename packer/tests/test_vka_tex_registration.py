"""Run the production texture registration path without a Vulkan device."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[2]
SOURCE = REPO / 'engine/gfx/vk_android/vka_tex_desc.c'
PRELUDE = r'''
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "vka_bind.h"
#define NVN_TEXTURE_TARGET_BUFFER 11
#define VLOG(...) ((void)0)
#define VRED_ONCE(...) ((void)0)   /* PEANUTS(upstream-candidate): treg_add can fail */
typedef struct { uint64_t serial; void *pool; struct { int target; } d; } tex_t;
typedef struct { int set_target, target; } view_t;
typedef struct { tex_t t; view_t v; uint8_t has_v, img; uint64_t pgen; } treg_ent;
static pthread_mutex_t g_tmu = PTHREAD_MUTEX_INITIALIZER;
#include "vka_treg.h"   // PEANUTS(upstream-candidate): the sparse registry the functions below use
static int g_gpu_end, *g_tdirty, g_ntd, g_tdcap;
static uint8_t *g_tdflag;
static _Atomic uint64_t *g_tver;
static _Atomic uint8_t *g_tisbuf;
static uint64_t nvn_pool_live(void *pool, void *unused, void *also_unused) {
    (void)pool; (void)unused; (void)also_unused; return 7;
}
'''
MAIN = r'''
int main(void) {
    const int id = 1031;
    tex_t texture = {.serial = 42, .d.target = NVN_TEXTURE_TARGET_BUFFER};
    view_t image_view = {.set_target = 1, .target = 2};
    view_t buffer_view = {.set_target = 1, .target = NVN_TEXTURE_TARGET_BUFFER};
    treg(id, &texture, NULL, 0);
    assert(vka_tex_id_is_buffer(id));
    assert(treg_lookup(id)->t.serial == 42 && treg_lookup(id)->pgen == 7 && g_gpu_end == id + 1);   // PEANUTS(upstream-candidate)
    assert(atomic_load(&g_tver[id]) == 1 && g_ntd == 1);
    treg(id, NULL, NULL, 0);
    assert(!vka_tex_id_is_buffer(id));
    treg_ent cleared = {0};
    assert(memcmp(treg_lookup(id), &cleared, sizeof cleared) == 0);   /* PEANUTS(upstream-candidate) */
    assert(atomic_load(&g_tver[id]) == 2 && g_ntd == 1 && g_tdflag[id]);
    // A view overrides a live texture's target, but cannot make a NULL registration live.
    treg(id, &texture, &image_view, 1);
    assert(!vka_tex_id_is_buffer(id) && treg_lookup(id)->img && treg_lookup(id)->has_v);   // PEANUTS(upstream-candidate)
    texture.d.target = 2;
    treg(id, &texture, &buffer_view, 0);
    assert(vka_tex_id_is_buffer(id));
    treg(id, NULL, &buffer_view, 1);
    assert(!vka_tex_id_is_buffer(id));
    assert(memcmp(treg_lookup(id), &cleared, sizeof cleared) == 0);   /* PEANUTS(upstream-candidate) */
    assert(atomic_load(&g_tver[id]) == 5);
    // Clearing a never-registered ID, and rejecting IDs outside the table.
    treg(id + 1, NULL, NULL, 1);
    assert(!vka_tex_id_is_buffer(id + 1) && g_ntd == 2);
    treg(-1, NULL, NULL, 0);
    // PEANUTS(upstream-candidate): an ID of a later full-size pool is kept on the CPU side only: looked up, never dirtied or versioned
    treg(1 << 20, NULL, NULL, 0);
    texture.d.target = NVN_TEXTURE_TARGET_BUFFER; texture.serial = 43;
    treg((1 << 20) + 5, &texture, NULL, 0);
    assert(treg_lookup((1 << 20) + 5)->t.serial == 43 && vka_tex_id_is_buffer((1 << 20) + 5) && !treg_lookup((1 << 20) + 6)->t.serial);
    assert(g_ntd == 2 && g_gpu_end == id + 2);
    treg(TREG_PAGES * TREG_PAGE, &texture, NULL, 0);
    assert(!treg_lookup(TREG_PAGES * TREG_PAGE)->t.serial);
    // Friends of Mineral Town: a combined handle with texture 0 and a nonzero sampler.
    vka_bstate state = {.tex_zero = vka_tex_zero};
    dmsh_vk_entry entry = {.bind_count = 1};
    dmsh_vk_bind binding = {.kind = DMSH_VK_KIND_TEX, .reg = 3, .skind = DMSH_VK_KIND_SAMP_TEX, .sreg = 3, .desc = 1};
    vka_res res;
    state.tex[1][3] = 881u << 20;
    assert(vka_walk(&state, 1, &entry, &binding, 0, 64, NULL, NULL, &res, 1, NULL, NULL, 0) == 1 && res.what == VKA_R_NULL);
    texture.d.target = 1;
    int ordinal = g_ntreg;
    treg(0, &texture, NULL, 0);
    assert(vka_walk(&state, 1, &entry, &binding, 0, 64, NULL, NULL, &res, 1, NULL, NULL, 0) == 1);
    assert(res.what == VKA_R_TEX && res.sid == 881 && res.tid == TREG_ZERO && treg_lookup(res.tid)->t.serial == 43);
    assert(treg_at(ordinal) == treg_lookup(TREG_ZERO) && treg_id(ordinal) == 0);
    assert(!treg_lookup(0)->t.serial && g_ntd == 2 && g_gpu_end == id + 2);
    assert(!treg_lookup(NVN_DPOOL_TEX_IDS)->t.serial && !vka_tex_zero(NVN_DPOOL_TEX_IDS));
    state.tex[1][3] = 0;
    assert(vka_walk(&state, 1, &entry, &binding, 0, 64, NULL, NULL, &res, 1, NULL, NULL, 0) == 1 && res.what == VKA_R_NULL);
    binding.sreg = 4;
    state.tex[1][4] = 881u << 20;
    assert(vka_walk(&state, 1, &entry, &binding, 0, 64, NULL, NULL, &res, 1, NULL, NULL, 0) == 1 && res.what == VKA_R_NULL);
    assert(vka_tex_zero(1 << 20) == 0);
    treg(1 << 20, &texture, NULL, 0);
    assert(vka_tex_zero(1 << 20) == 1 << 20);
    treg(0, &texture, NULL, 1);
    assert(!vka_tex_zero(0));   // image registration, not a sampled texture
    treg(0, &texture, NULL, 0);
    treg(0, NULL, NULL, 0);
    assert(!vka_tex_zero(0));
    for (int i = 0; i < TREG_PAGES; i++) free(g_tpage[i]);
    free(g_tdirty); free(g_tdflag); free(g_tver); free(g_tisbuf);
    return 0;
}
'''


class TextureRegistration(unittest.TestCase):
    def test_register_clear_and_view_targets(self):
        cc = shutil.which('cc')
        if not cc:
            self.skipTest('needs a C compiler')
        source = SOURCE.read_text()
        # Compile the actual registration and dirty-list functions, not a test copy.
        functions = source[source.rindex('static void dirty(int **list,'):source.index('void gpb_reg_tex(int id,')]
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / 'registration.c').write_text(PRELUDE + functions + MAIN)
            build = subprocess.run([cc, '-std=c11', '-O1', '-fsanitize=undefined', '-fno-sanitize-recover=all',
                                    '-pthread', '-I', str(SOURCE.parent),  # vka_treg.h
                                    str(path / 'registration.c'), str(SOURCE.parent / 'vka_bind.c'), '-o', str(path / 'registration')],
                                   capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([str(path / 'registration')], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)


if __name__ == '__main__':
    unittest.main()
