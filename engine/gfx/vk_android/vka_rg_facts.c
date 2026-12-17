// PEANUTS: the render graph's plan next to the replay (DM_VK_RG_SHADOW, live, default 0). At a submission's first run the render graph (crates/rt-rendergraph)
// lowers its records and plans where its passes end; every pass the replay then ends is reported with the record it ends at and its cause (vka_draw.c
// vka_rp_end_why), and at the final commit the two are compared per cause (pn_rg_shadow_*). Nothing the replay records changes. This file hands the render graph
// what it reads of the replay through three callbacks, all from lookups that make and load nothing: a command segment's bytes, a render-target record's
// attachments (vka_tex_rt_extent; a view format with no Vulkan format is logged once by vka_fmt_of, as the pass would) and a program bind's facts
// (vka_prog_shaders_peek, vka_tf_noted). With it and DM_VK_RG_RULES off the replay makes no call into the render graph and takes no lock for it: vka_rg_rec is one pointer
// test per record. The replay thread alone calls in here (the render graph refuses other threads). A build without the render graph's library
// (PN_HAS_RT_RENDERGRAPH unset) compares nothing.
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_bindprog.h"
#include "vka_cmdhandle.h"
#include "vka_hal.h"
#include "vka_tf.h"
#include "../../include/pn_rendergraph.h"
#include "../../include/pn_pso.h"
#if defined(PN_HAS_RT_CONFIG) && PN_HAS_RT_CONFIG
#include "../../include/pn_engine_config.h"
#define RG_LIVE_ON() ({ struct PnLiveControls *l_ = vka_rt_live(); l_ && atomic_load_explicit(&l_->rg_shadow, memory_order_relaxed); })
// DM_VK_RG_RULES: the rules applied, of those with an apply side (L2); -1, the GPU profile's rules: none yet
#define RG_RULES() ({ struct PnLiveControls *l_ = vka_rt_live(); int32_t r_ = l_ ? atomic_load_explicit(&l_->rg_rules, memory_order_relaxed) : 0; r_ > 0 ? (uint32_t)r_ & PN_RG_RULE_L2_CLEAR : 0u; })
#else
#define RG_LIVE_ON() 0
#define RG_RULES() 0u
#endif
#include <string.h>

uint32_t *vka_rg_n;
uint32_t vka_rg_at;

#if defined(PN_HAS_RT_RENDERGRAPH) && PN_HAS_RT_RENDERGRAPH
_Static_assert(sizeof(const uint8_t *) == sizeof(uint64_t), "command handles are handed over as 64-bit values"); _Static_assert(offsetof(view_t, base_level) == 2 && offsetof(view_t, format) == 4 && offsetof(view_t, min_layer) == 6 && offsetof(view_t, nlayers) == 8, "the render graph reads a view as 16-bit words");
static PnRenderGraph *g_rg;
static int g_rg_was_on, g_rg_refused; static uint32_t g_rules;   // (g_rules: the rules the render graph was made with)
static uint64_t g_sub;     // the submission being replayed, while vka_rg_n is set
static uint64_t g_ndone;   // compared submissions, for the summary line

// ---------- Callbacks (inside pn_rg_shadow_submit only) ----------
// A command segment from addr to its END or JUMP, as the replay walks it; NULL for a record that cannot be one (the render graph then plans nothing for the
// submission)
static const uint8_t *seg_cb(void *ctx, uint64_t addr, size_t *len) {
    (void)ctx;
    const uint8_t *p = (const uint8_t *)(uintptr_t)addr; size_t n = 0;
    if (!p || vka_cmd_bad(p)) return NULL;
    for (;;) {
        op_hdr h; memcpy(&h, p + n, sizeof h);
        if (h.size < 8 || (h.size & 7) || h.size > (64u << 20) || h.op >= OP_COUNT_) return NULL;
        n += h.size;
        if (h.op == OP_END || h.op == OP_JUMP) break;
        if (n > (256u << 20)) return NULL;
    }
    *len = n;
    return p;
}
// One attachment as the pass begin attaches it (vka_draw.c): a colour target through its view's format when that is a colour format, the depth target in its
// texture's own format when that is a depth or stencil format (the render graph tells the view from the record itself). kind out: that format's vka_fmt kind, -1 when it
// is left out
static void att(const tex_t *t, const view_t *v, int has_v, int depth, PnRgAttachment *a, int *kind) {
    *kind = -1;
    if (!t) return;
    vka_fmt f;
    if (!vka_fmt_of(!depth && has_v && v->set_format ? v->format : t->d.format, &f) || (depth ? f.kind < 3 : f.kind >= 3)) return;
    uint32_t w, h, nl; int r = vka_tex_rt_extent(t, v, has_v, &w, &h, &nl);
    if (r < 0) return;
    if (!r) {   // shortcut: no image yet, so its shape as img_create lays it out (no sparse base level, scaling or 1D rows); the first pass makes the image
        vka_img s; memset(&s, 0, sizeof s);
        int is3d = t->d.target == NVN_TEXTURE_TARGET_3D;
        s.d = t->d; s.w = t->d.width ? t->d.width : 1; s.h = t->d.height ? t->d.height : 1; s.depth = is3d && t->d.depth ? t->d.depth : 1;
        s.layers = is3d || !t->L.layers ? 1 : t->L.layers; s.levels = t->d.levels ? t->d.levels : 1;
        uint32_t lv, l0; vka_img_rt_range(&s, v, has_v, &lv, &l0, &nl);
        if (lv < s.levels) { w = s.w >> lv ? s.w >> lv : 1; h = s.h >> lv ? s.h >> lv : 1; }
    }
    if (!nl) return;
    *a = (PnRgAttachment){.serial = t->serial, .width = w, .height = h, .layers = nl, .channels = vka_fmt_chan_mask(f.view), .present = true};
    *kind = f.kind;
}
static void targets_cb(void *ctx, const void *rec, PnRgTargets *out) {
    (void)ctx;
    const p_set_rt *rt = rec;
    int n = rt->n < 0 ? 0 : rt->n > 8 ? 8 : rt->n, kind;
    out->n_colors = (uint8_t)n;
    uint32_t w = UINT32_MAX, h = UINT32_MAX, layers = UINT32_MAX;
    for (int i = 0; i <= n; i++) {
        PnRgAttachment *a = i < n ? &out->colors[i] : &out->depth;
        if (i < n) att(rt->color[i], &rt->cview[i], rt->has_cview[i], 0, a, &kind);
        else att(rt->depth, &rt->dview, rt->has_dview, 1, a, &kind);
        if (i == n && kind >= 3) { out->depth_aspect = kind == 3 || kind == 5; out->stencil_aspect = kind == 4 || kind == 5; }
        if (!a->present) continue;
        if (a->width < w) w = a->width;
        if (a->height < h) h = a->height;
        if (a->layers < layers) layers = a->layers;
    }
    if (w != UINT32_MAX) { out->width = w; out->height = h; out->layers = layers; }   // (no attachment: 0, the render graph takes the viewport's)
}
// The shader writes memory as vka_draw.c draw_writes counts a binding: storage or atomic access, raw global stores (their write log), or a binding of a kind the
// library could not tell (the resource walk refuses it, and a draw whose walk failed counts as writing)
static int sh_writes(const vka_shader *s) {
    for (uint32_t j = 0; j < s->e->bind_count; j++)
        if ((s->b[j].flags & (DMSH_VK_BF_RW | DMSH_VK_BF_ATOMIC)) || s->b[j].kind == DMSH_VK_KIND_GMEM_LOG || s->b[j].kind == DMSH_VK_KIND_UNKNOWN) return 1;
    return 0;
}
// A BindProgram for NVN stages: the stages it binds as vka_draw.c vka_state_op does, and the program's facts when its shaders were resolved before
static uint32_t bind_cb(void *ctx, uint64_t prog, uint32_t stages, PnRgProgramFacts *out) {
    (void)ctx;
    const prog_t *p = (const prog_t *)(uintptr_t)prog;
    unsigned m = stages;
    if (!p) return m & ~VKA_BINDPROG_COMPUTE;
    vka_progsh ps = {0}; int known = p->serial && vka_prog_shaders_peek(p, &ps) && !(ps.bad & VKA_BAD_MISSING);
    if (m & 1) m = vka_bindprog_mask(m, 1, known, known && (ps.sh[0] || (ps.bad & 1)), known && (ps.sh[6] || ps.sh[7] || (ps.bad & 0xc0)));
    else m &= ~VKA_BINDPROG_COMPUTE;
    out->key = p->serial; out->bound = true; out->known = known;
    if (!known) return m;
    PnPsoFsFacts ff; const vka_shader *fs = ps.sh[1];   // the pixel shader's facts (crates/rt-pso, scanned when its base module was made) and its colour output locations
    if (fs && fs->e && pn_pso_facts_get(fs->key, &ff)) { *out = (PnRgProgramFacts){.key = out->key, .bound = true, .known = true, .facts_known = true, .fs_discard = ff.discard, .fs_sample_mask = ff.sample_mask, .fs_depth_write = ff.depth_write, .unbounded_reads = ff.unbounded_reads}; out->fs_outputs = fs->e->fout_mask; }   // (all output locations: a blended target is written even where fcomp has no component)
    for (int st = 0; st < VKA_NSTAGE; st++) {
        const vka_shader *s = ps.sh[st];
        if (s && ((st == 2 && s->gs_fx > 0) || sh_writes(s))) out->writing_stages |= 1u << st;
    }
    out->tf_capture = ps.sh[0] && !ps.sh[2] && !ps.sh[3] && !ps.sh[4] && vka_tf_noted(ps.sh[0]);
    return m;
}

// ---------- The replay's side ----------
int vka_rg_begin(uint64_t queue, uint64_t sub, const uint64_t *h, uint32_t n) {
    uint32_t rules = RG_RULES(); int on = RG_LIVE_ON() || rules, was = g_rg_was_on;   // (a rule applied plans as the comparison does)
    g_rg_was_on = on;
    if (!on || g_rg_refused) return 0;
    if (g_rg && (!was || rules != g_rules)) { pn_rg_destroy(g_rg); g_rg = NULL; }   // on again: what it knew of the queues before the gap is stale; other rules: made again
    if (!g_rg) {
        PnRgConfig c = {.abi_version = (uint32_t)PN_RG_ABI_MAJOR << 16 | PN_RG_ABI_MINOR, .rule_mask = g_rules = rules, .policy = {.split_inside_pass = !vka_hal_no_midpass_split()}};   // (the HAL's split policy)
        if (!(g_rg = pn_rg_create(&c))) { g_rg_refused = 1; VRED("render graph comparison: the render graph refused this build's header (ABI %u.%u): off", PN_RG_ABI_MAJOR, PN_RG_ABI_MINOR); return 0; }
    }
    PnRgShadowSwitches sw;
    if (!vka_rg_switches(&sw)) return 0;   // (no command buffer: the replay opens no pass in this submission)
    PnRgShadowHooks k = {.ctx = NULL, .segment = seg_cb, .targets = targets_cb, .bind = bind_cb};
    pn_rg_shadow_submit(g_rg, queue, sub, h, n, &k, &sw);   // (one it could not plan is counted failed there; its ends and done are absorbed)
    return 1;
}
void vka_rg_enter(uint64_t sub, uint32_t *count) { g_sub = sub; vka_rg_n = count; }
void vka_rg_commit(int parked) { if (vka_rg_n && !parked) vka_rg_at = *vka_rg_n; }   // before the commit's pass end: the final one is after the last record
void vka_rg_leave(int parked) {
    if (!vka_rg_n) return;
    vka_rg_n = NULL;
    if (parked) return;
    pn_rg_shadow_done(g_rg, g_sub);
    if (++g_ndone == 500 || !(g_ndone % 2000)) vka_rg_log_summary();
}
void vka_rg_log_summary(void) { char b[1024]; if (g_rg && RG_LIVE_ON() && pn_rg_shadow_summary(g_rg, b, sizeof b)) VLOG("render graph comparison: %s", b); }   // also at a replay's end (vka_replay.c)
void vka_rg_end(uint32_t bits) { if (vka_rg_n) pn_rg_shadow_end(g_rg, g_sub, vka_rg_at, bits); }
void vka_rg_cond(uint32_t outcome) { if (vka_rg_n) pn_rg_shadow_cond(g_rg, g_sub, outcome); }
// L2: the queued clears the plan folds into the pass beginning at this record (bit k: c[k]), each covering exactly the area w x h, and only where every queued
// clear of its image folds (one image's clears keep their order even if the queues differ); -1: the replay decides (no such pass, or another queue length)
int vka_rg_fold(const vka_pclear *c, int n, uint32_t w, uint32_t h) {
    PnRgPlanPass p; int m = 0, m0; if (!vka_rg_n || !g_rules || pn_rg_plan_pass_at(g_rg, g_sub, vka_rg_at, &p) || p.clears_queued != n) return -1;
    for (int k = 0; k < n; k++) m |= (p.clear_fold >> k & 1) && !c[k].rc.offset.x && !c[k].rc.offset.y && c[k].rc.extent.width == w && c[k].rc.extent.height == h ? 1 << k : 0;
    m0 = m; for (int k = 0; k < n; k++) for (int j = 0; j < n; j++) if (c[j].im == c[k].im && !(m0 >> j & 1)) m &= ~(1 << k);
    return m; }
void vka_rg_flush_wait(VkCommandBuffer cb) { PnRgBarrier b; if (vka_rg_n && g_rg && cb && !pn_rg_cb_switch(g_rg, PN_RG_CB_FLUSH_WAIT, &b) && b.emit) vka_barrier_stages(cb, b.src_stage, b.src_access, b.dst_stage, b.dst_access); }   // (the tracker is not fed in the comparison: no barrier until passes are planned)
#else
int vka_rg_begin(uint64_t queue, uint64_t sub, const uint64_t *h, uint32_t n) { (void)queue; (void)sub; (void)h; (void)n; return 0; }
void vka_rg_enter(uint64_t sub, uint32_t *count) { (void)sub; (void)count; }
void vka_rg_commit(int parked) { (void)parked; }
void vka_rg_leave(int parked) { (void)parked; } void vka_rg_log_summary(void) {}
void vka_rg_end(uint32_t bits) { (void)bits; }
void vka_rg_cond(uint32_t outcome) { (void)outcome; } int vka_rg_fold(const vka_pclear *c, int n, uint32_t w, uint32_t h) { (void)c; (void)n; (void)w; (void)h; return -1; }
void vka_rg_flush_wait(VkCommandBuffer cb) { (void)cb; }
#endif
#endif
