// The game's barriers between compute dispatches (Android): recorded as the narrowest Vulkan barrier that keeps NVN's ordering (the choice: crates/rt-rendergraph gbar.rs).
// A game whose compute dispatches are many and small (Pokémon Pokopia's GPU particle emitters: up to 1,500 1-group dispatches a frame, each followed by the game's barrier)
// paid a full ALL_COMMANDS barrier for each, about 8 us of Adreno GPU time apiece (peanuts-docs/reference/rendering.md "A full barrier between the game's compute dispatches").
// A game barrier taken outside a draw pass (vka_exec.c OP_BARRIER) is left pending here when nothing but dispatches and state was recorded since the last full barrier; the
// command recorded next into the replay's command buffer decides what it becomes. To see every command, the vk table's work commands go through here (vka_gbar_install,
// on top of the command encoder's entries): copies, fills, updates, clears, blits, resolves, a pass's begin, dispatches and pipeline barriers. State commands, and the draws
// and clears inside a pass (a pass begins with a work command, which settles anything pending), are not wrapped. Commands into any other command buffer, or from any other
// thread, pass straight through.
// DM_VK_BAR_NARROW=0 (live) records every game barrier as a full barrier at once, as before.
// Rule B3 (DM_VK_RG_RULES) leaves a pass's end barrier pending the same way (vka_gbar_pass_end): a pass begin the plan sees as quiet gets it for the pixel stages only.

#if defined(__ANDROID__)
#include "vka.h"
#include "../../include/pn_rendergraph.h"   // the choice of barrier: crates/rt-rendergraph gbar.rs
#if defined(PN_HAS_RT_CONFIG) && PN_HAS_RT_CONFIG
#include "../../include/pn_engine_config.h"
#define GBAR_LIVE_BOOL(field, def) \
    ({ struct PnLiveControls *l_ = vka_rt_live(); l_ ? (atomic_load_explicit(&l_->field, memory_order_relaxed) ? 1 : 0) : (int)(def); })
#else
#define GBAR_LIVE_BOOL(field, def) ((int)(def))
#endif

static _Atomic(VkCommandBuffer) g_tcb;   // the replay's command buffer being recorded (vka_gbar_cb); the state below is the replay thread's
static _Atomic int g_clear_only;         // one-shot flag: the next pass begin on g_tcb is clear-only (PN_RG_GBAR_C_CLEAR_ONLY)
static PnRgGbar G;           // the rule's state for the command buffer being recorded
static PnRgGbarStats GS0;   // its counters at the last statistics line

#define GB_FNS(X) X(vkCmdPipelineBarrier) X(vkCmdCopyBuffer) X(vkCmdUpdateBuffer) X(vkCmdFillBuffer) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) \
    X(vkCmdCopyImage) X(vkCmdBlitImage) X(vkCmdResolveImage) X(vkCmdClearColorImage) X(vkCmdClearDepthStencilImage) X(vkCmdBeginRendering) X(vkCmdBeginRenderPass) \
    X(vkCmdDispatch) X(vkCmdDispatchIndirect) X(vkCmdDispatchBase)
#define GB_DECL(f) PFN_##f f;
static struct { GB_FNS(GB_DECL) } N;   // the next layer (the encoder's entries, or the driver's)

static void rec(VkCommandBuffer cb) {   // the barrier the rule chose (gbar.rs: the game's, or a pass end's left pending)
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = G.out.src_access, .dstAccessMask = G.out.dst_access};
    N.vkCmdPipelineBarrier(cb, G.out.src_stage, G.out.dst_stage, 0, 1, &mb, 0, NULL, 0, NULL);
}
static inline void pre(VkCommandBuffer cb, int kind) {
    if (!cb || cb != atomic_load_explicit(&g_tcb, memory_order_relaxed)) return;
    if (kind == PN_RG_GBAR_C_BEGIN) {
        if (atomic_exchange_explicit(&g_clear_only, 0, memory_order_relaxed))
            kind = PN_RG_GBAR_C_CLEAR_ONLY;
        else if (vka_rg_quiet())
            kind = PN_RG_GBAR_C_BEGIN_QUIET;   // (the plan, asked on the replay's thread only)
    }
    uint32_t b = pn_rg_gbar_cmd(&G, (uint32_t)kind, NULL);
    if (b)
        rec(cb);
}
#define W(f, kind, params, ...) static void VKAPI_CALL g_##f params { pre(cb, kind); N.f(cb, __VA_ARGS__); }
W(vkCmdCopyBuffer, PN_RG_GBAR_C_WORK, (VkCommandBuffer cb, VkBuffer s, VkBuffer d, uint32_t n, const VkBufferCopy *r), s, d, n, r)
W(vkCmdUpdateBuffer, PN_RG_GBAR_C_WORK, (VkCommandBuffer cb, VkBuffer d, VkDeviceSize o, VkDeviceSize n, const void *p), d, o, n, p)
W(vkCmdFillBuffer, PN_RG_GBAR_C_WORK, (VkCommandBuffer cb, VkBuffer d, VkDeviceSize o, VkDeviceSize n, uint32_t v), d, o, n, v)
W(vkCmdCopyBufferToImage, PN_RG_GBAR_C_WORK, (VkCommandBuffer cb, VkBuffer b, VkImage im, VkImageLayout l, uint32_t n, const VkBufferImageCopy *r), b, im, l, n, r)
W(vkCmdCopyImageToBuffer, PN_RG_GBAR_C_WORK, (VkCommandBuffer cb, VkImage im, VkImageLayout l, VkBuffer b, uint32_t n, const VkBufferImageCopy *r), im, l, b, n, r)
W(vkCmdCopyImage, PN_RG_GBAR_C_WORK, (VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageCopy *r), s, sl, d, dl, n, r)
W(vkCmdBlitImage, PN_RG_GBAR_C_WORK, (VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageBlit *r, VkFilter f), s, sl, d, dl, n, r, f)
W(vkCmdResolveImage, PN_RG_GBAR_C_WORK, (VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageResolve *r), s, sl, d, dl, n, r)
W(vkCmdClearColorImage, PN_RG_GBAR_C_WORK, (VkCommandBuffer cb, VkImage im, VkImageLayout l, const VkClearColorValue *v, uint32_t n, const VkImageSubresourceRange *r), im, l, v, n, r)
W(vkCmdClearDepthStencilImage, PN_RG_GBAR_C_WORK, (VkCommandBuffer cb, VkImage im, VkImageLayout l, const VkClearDepthStencilValue *v, uint32_t n, const VkImageSubresourceRange *r), im, l, v, n, r)
W(vkCmdBeginRendering, PN_RG_GBAR_C_BEGIN, (VkCommandBuffer cb, const VkRenderingInfo *ri), ri)
W(vkCmdBeginRenderPass, PN_RG_GBAR_C_BEGIN, (VkCommandBuffer cb, const VkRenderPassBeginInfo *rb, VkSubpassContents sc), rb, sc)
W(vkCmdDispatch, PN_RG_GBAR_C_DISPATCH, (VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z), x, y, z)
W(vkCmdDispatchIndirect, PN_RG_GBAR_C_DISPATCH_IND, (VkCommandBuffer cb, VkBuffer b, VkDeviceSize o), b, o)
W(vkCmdDispatchBase, PN_RG_GBAR_C_DISPATCH, (VkCommandBuffer cb, uint32_t bx, uint32_t by, uint32_t bz, uint32_t x, uint32_t y, uint32_t z), bx, by, bz, x, y, z)
// A full barrier (vka_barrier_at: every stage, every write to every read) covers anything pending; any other barrier (an image's layout change, the submission's end
// toward the host) is work of its own: what is pending is recorded before it
static void VKAPI_CALL g_vkCmdPipelineBarrier(VkCommandBuffer cb, VkPipelineStageFlags s, VkPipelineStageFlags d, VkDependencyFlags f, uint32_t nm, const VkMemoryBarrier *m,
                                              uint32_t nb, const VkBufferMemoryBarrier *b, uint32_t ni, const VkImageMemoryBarrier *i) {
    // PEANUTS begin: treat COMPUTE->ALL as PN_RG_GBAR_C_FULL (avoids duplicate settle) and reset since to none after non-compute scoped barriers to ALL_COMMANDS
    // (pn_rg_gbar_host); DM_VK_BAR_SCOPED=0 (live) keeps the rule from before them
    int full = 0, dst_all = 0, scoped = vka_bar_scoped();
    for (uint32_t k = 0; k < nm && !full; k++) {
        uint32_t h = pn_rg_gbar_host(s, d, m[k].srcAccessMask, m[k].dstAccessMask, nb || ni, scoped);
        if (h == PN_RG_GBAR_H_FULL) full = 1; else if (h == PN_RG_GBAR_H_SINCE_NONE) dst_all = 1;
    }
    pre(cb, full ? PN_RG_GBAR_C_FULL : PN_RG_GBAR_C_BARRIER);
    N.vkCmdPipelineBarrier(cb, s, d, f, nm, m, nb, b, ni, i);
    if (dst_all && cb && cb == atomic_load_explicit(&g_tcb, memory_order_relaxed)) pn_rg_gbar_since_nothing(&G);
    // PEANUTS end
}
#define GB_HOOK(f) N.f = vk.f; if (N.f) vk.f = g_##f;
void vka_gbar_install(void) {   // vka_dev.c, after vka_enc_install
    static int done; if (done) return; done = 1;
    GB_FNS(GB_HOOK)
}
// The replay's command buffer: a submission's first, or the next part's (vka_exec.c). What came before it is not known until its first full barrier
void vka_gbar_cb(VkCommandBuffer cb) {
    atomic_store_explicit(&g_clear_only, 0, memory_order_relaxed);
    pn_rg_gbar_reset(&G);
    atomic_store_explicit(&g_tcb, cb, memory_order_relaxed);
}
// Mark the next vkCmdBeginRendering / vkCmdBeginRenderPass on the replay's command buffer as clear-only (one-shot).
// Callers must only mark passes with no draws and no shader stages reading prior pending writes (gbar.rs Cmd::ClearOnly).
void vka_gbar_clear_only(int on) {
    atomic_store_explicit(&g_clear_only, on ? 1 : 0, memory_order_relaxed);
}
// Before the command buffer ends (a part of the submission goes to the queue): what is pending or owed, recorded (a barrier in one part covers the parts after it)
void vka_gbar_settle(VkCommandBuffer cb) { pre(cb, PN_RG_GBAR_C_WORK); }
// A game barrier outside a draw pass (vka_exec.c OP_BARRIER): 1 = taken, 0 = the caller records the full barrier
int vka_gbar_game(VkCommandBuffer cb, uint32_t bits) {
    if (!cb || cb != atomic_load_explicit(&g_tcb, memory_order_relaxed) || vka_rp_is_open()) { pn_rg_gbar_game(&G, bits, false); return 0; }   // (counted full; nothing changes)
    if (!pn_rg_gbar_game(&G, bits, GBAR_LIVE_BOOL(bar_narrow, 1) != 0)) return 0;
    // The dispatches before it need no barrier of the host's after them ("Dispatch order"): this one is recorded before any other work
    { extern uint64_t vka_disp_cleared; VkCommandBuffer p = cb; if (atomic_compare_exchange_strong(&vka_disp_pend, &p, VK_NULL_HANDLE)) vka_disp_cleared++; }
    return 1;
}
// A pass's end barrier (vka_draw.c rp_end): rule B3 (DM_VK_RG_RULES) leaves it pending, and the command recorded next decides it (gbar.rs pass_end)
void vka_gbar_pass_end(VkCommandBuffer cb, uint32_t src, uint32_t src_acc, uint32_t dst, uint32_t dst_acc, int rules) {
    PnRgBarrier eb = {src, src_acc, dst, dst_acc, true};
    int ours = cb && cb == atomic_load_explicit(&g_tcb, memory_order_relaxed);
    if (!ours || pn_rg_gbar_pass_end(&G, &eb, rules, vka_bar_scoped()))
        vka_barrier_stages(cb, eb.src_stage, eb.src_access, eb.dst_stage, eb.dst_access);
}
// The replay statistics line (vka_exec.c, every 300 frames)
void vka_gbar_stats(char *b, size_t n, double frames) { pn_rg_gbar_stats_line(&G, &GS0, frames, b, n); }
#endif
