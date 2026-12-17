// Synthetic ARM32 import table and guest window. Never pass a native
// function pointer back to the emulated program.
#include "bridges.h"
#define DM_ARM32_IMPL
#include "arm32.h"
#include "../../gfx/nvn/nvn_protos.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static _Alignas(16) uint8_t window[32768];
static unsigned inits, queries, resolved;
static void *map(uint32_t addr, uint32_t bytes, int write) {
    if (!addr || addr >= sizeof window || bytes > sizeof window - addr ||
        (write && addr < 1024)) return NULL;
    return window + addr;
}

static void init(void *address, unsigned long bytes) {
    assert(address == window + 4096 && bytes == 8192);
    ++inits;
}
static void integer(const NVNdevice *d, NVNdeviceInfo item, int *out) {
    assert(!d && (unsigned)item == 1 && out == (int *)(window + 1024));
    *out = 313;
    ++queries;
}
static void defaults(NVNdeviceBuilder *builder) {
    assert((void *)builder == window + 2048);
    builder->reserved[0] = 77;
}
static NVNdevice *live_dev;
static NVNboolean initialize(NVNdevice *device, const NVNdeviceBuilder *builder) {
    assert(device && (void *)device != window + 4096 && builder->reserved[0] == 77);
    live_dev = device;
    return 1;
}
static void finalize_dev(NVNdevice *device) {
    assert(device == live_dev);
    live_dev = NULL;
}
static PFNNVNGENERICFUNCPTRPROC proc(const NVNdevice *d, const char *name) {
    assert(!d);
    ++resolved;
    if (!strcmp(name, "nvnDeviceGetInteger")) return (PFNNVNGENERICFUNCPTRPROC)integer;
    if (!strcmp(name, "nvnDeviceBuilderSetDefaults")) return (PFNNVNGENERICFUNCPTRPROC)defaults;
    if (!strcmp(name, "nvnDeviceInitialize")) return (PFNNVNGENERICFUNCPTRPROC)initialize;
    if (!strcmp(name, "nvnDeviceFinalize")) return (PFNNVNGENERICFUNCPTRPROC)finalize_dev;
    if (!strcmp(name, "nvnCommandBufferMultiDrawArraysIndirectCount")) return (PFNNVNGENERICFUNCPTRPROC)abort;
    return NULL;
}
static void *boot(const char *name) {
    assert(!strcmp(name, "nvnDeviceGetProcAddress"));
    return (void *)proc;
}
static void *lookup(const char *name) {
    if (!strcmp(name, "_ZN2nv18InitializeGraphicsEPvm")) return (void *)init;
    if (!strcmp(name, "nvnBootstrapLoader")) return (void *)boot;
    return NULL;
}
static uint32_t slot(uint32_t pc) {
    assert(pc >= ARM32_HLE_BASE && pc < ARM32_HLE_BASE + 4*ARM32_HLE_MAX_SLOTS && !(pc & 3));
    return (pc - ARM32_HLE_BASE)/4;
}
static uint32_t find(A32Bindings *b, uint32_t proc_slot, const char *name) {
    strcpy((char *)window + 64, name);
    uint32_t r[4] = {0,64,21,22};
    assert(a32_call_forced(b, proc_slot, r) == 1 && r[1] == 64 && r[2] == 21 && r[3] == 22);
    return r[0];
}

static void test_programs_and_states(void);

int main(void) {
    A32Set *set = calloc(1, sizeof *set + sizeof(Module));
    assert(set);
    set->count = 1;
    Module *m = set->modules;
    uint32_t image[256] = {0};
    m->data = (uint8_t *)image;
    m->nseg = 3;
    m->seg[1] = (Segment){.va = 600, .bytes = 48};
    strcpy((char *)m->data + 600, "NintendoSDK_nnSdk-8_2_0");
    m->tag[SYMTAB] = 64;
    m->tag[STRTAB] = 256;
    m->tag[JMPREL] = 512;
    m->tag[PLTRELSZ] = 4*8;
    strcpy((char *)m->data + 257, "_ZN2nv18InitializeGraphicsEPvj");
    strcpy((char *)m->data + 320, "nvnBootstrapLoader");
    for (unsigned i=0; i<4; ++i) {
        image[20+i*4] = i ? 64 : 1;
        m->data[80+16*i+12] = i < 2 ? 0x12 : 0x10;
        image[128+2*i] = 768+4*i;
        image[129+2*i] = ((i+1)<<8) | (i == 3 ? 21 : 22);
    }
    A32Bindings b, other = {0};
    assert(!a32_bind_forced(&b,set,lookup) && b.count == 2 && b.sdk_major == 8);
    b.map = map;
    assert(image[193] == image[194] && !image[195]);
    uint32_t setup = slot(image[192]), loader = slot(image[193]);
    uint32_t r[4] = {4096,8192,0,0};
    assert(a32_call_forced(&b,setup,r)==1 && inits==1 && r[0]==4096);
    r[1] = UINT32_MAX;
    assert(a32_call_forced(&b,setup,r)==-1 && inits==1);
    r[0] = sizeof window - 1;
    window[r[0]] = 'x';
    assert(a32_call_forced(&b,loader,r)==-1);
    r[0] = 128;
    strcpy((char *)window+128,"nvnDeviceGetProcAddress");
    assert(a32_call_forced(&b,loader,r)==1);
    uint32_t ps = slot(r[0]);
    assert(!find(&b,ps,"unknown") && !resolved);
    uint32_t query = slot(find(&b,ps,"nvnDeviceGetInteger"));
    assert(query == slot(find(&b,ps,"nvnDeviceGetInteger")) && resolved==1);
    r[0]=0; r[1]=1; r[2]=1024;
    assert(!a32_call_forced(&other,query,r));
    assert(a32_call_forced(&b,query,r)==1 && queries==1 && *(int *)(window+1024)==313);
    r[2]=64;
    assert(a32_call_forced(&b,query,r)==-1 && queries==1);
    uint32_t builder = slot(find(&b,ps,"nvnDeviceBuilderSetDefaults"));
    r[0]=2048;
    assert(a32_call_forced(&b,builder,r)==1);
    uint32_t device = slot(find(&b,ps,"nvnDeviceInitialize"));
    r[0]=4096; r[1]=2048;
    assert(a32_call_forced(&b,device,r)==1 && r[0]==1 && live_dev);
    uint32_t draw = slot(find(&b,ps,"nvnCommandBufferMultiDrawArraysIndirectCount"));
    assert(a32_call_forced(&b,draw,r)==-2);
    a32_close_pools(&b);
    assert(!live_dev);
    free(set);
    puts("PASS A32 graphics aliases, SDK, bounds, NVN slots, queries, device and unsupported calls");
    test_programs_and_states();
}

static _Alignas(16) uint8_t pheap[65536];
static void *pmap(uint32_t addr, uint32_t bytes, int write) {
    (void)write;
    if (addr < ARM32_HEAP_START) return NULL;
    uint32_t off = addr - ARM32_HEAP_START;
    if (off >= sizeof pheap || bytes > sizeof pheap - off) return NULL;
    return pheap + off;
}
static void *p_pool_mem, *phys_pool_mem;
static size_t p_pool_sz;
static NVNmemoryPool *live_phys_pool, *live_virt_pool;
static uint8_t *virt_host_mem;
static NVNcommandBuffer *live_cmd;
static uint64_t seen_ubo_addr, seen_ibuf_addr, seen_upd_addr;
static size_t seen_ubo_sz, seen_upd_sz;
static int seen_base_v, seen_vp_h;
static float seen_clear_ds;
static NVNprogram *live_prog;
static uint64_t seen_shader_data;
static const void *seen_shader_ctl;
static float seen_clear_depth;
static void pm_def(NVNmemoryPoolBuilder *b) { memset(b, 0, sizeof *b); }
static void pm_dev(NVNmemoryPoolBuilder *b, NVNdevice *d) { (void)b; (void)d; }
static void pm_sto(NVNmemoryPoolBuilder *b, void *m, size_t s) { (void)b; p_pool_mem = m; if (m) phys_pool_mem = m; p_pool_sz = s; }
static void pm_flg(NVNmemoryPoolBuilder *b, int f) { (void)b; (void)f; }
static NVNboolean pm_init(NVNmemoryPool *p, const NVNmemoryPoolBuilder *b) {
    (void)b;
    if (p_pool_mem) live_phys_pool = p;
    else live_virt_pool = p;
    return 1;
}
static void pm_fini(NVNmemoryPool *p) { (void)p; }
static NVNbufferAddress pm_gpu(const NVNmemoryPool *p) {
    if (p == live_virt_pool) return (NVNbufferAddress)(uintptr_t)(virt_host_mem ? virt_host_mem : pheap);
    return (NVNbufferAddress)(uintptr_t)phys_pool_mem;
}
static NVNboolean pm_map_virt(NVNmemoryPool *p, int n, const NVNmappingRequest *rq) {
    typedef struct { NVNmemoryPool *phys; int64_t poff, voff; uint64_t size; int32_t sc, pad; } Req;
    const Req *req = (const Req *)rq;
    assert(p == live_virt_pool && n == 1 && req[0].phys == live_phys_pool &&
           req[0].poff == 0 && req[0].voff == 0 && req[0].size == 4096 && req[0].sc == 0);
    virt_host_mem = (uint8_t *)phys_pool_mem;
    return 1;
}
static NVNboolean cb_init(NVNcommandBuffer *c, NVNdevice *d) { assert(c && d == live_dev); live_cmd = c; return 1; }
static void cb_fini(NVNcommandBuffer *c) { assert(c == live_cmd); live_cmd = NULL; }
static void cb_bind_ubo(NVNcommandBuffer *c, NVNshaderStage st, int idx, NVNbufferAddress a, size_t sz) {
    assert(c == live_cmd && st == NVN_SHADER_STAGE_FRAGMENT && idx == 2);
    seen_ubo_addr = a; seen_ubo_sz = sz;
}
static void cb_clear_ds(NVNcommandBuffer *c, float d, uint32_t dm, int sv, int sm) {
    assert(c == live_cmd && dm == 1 && sv == 0x10 && sm == 0xff);
    seen_clear_ds = d;
}
static void cb_set_vp(NVNcommandBuffer *c, int x, int y, int w, int h) {
    assert(c == live_cmd && x == 10 && y == 20 && w == 1280);
    seen_vp_h = h;
}
static void cb_draw_ebv(NVNcommandBuffer *c, NVNdrawPrimitive p, NVNindexType it, int n, NVNbufferAddress ib, int bv) {
    assert(c == live_cmd && p == NVN_DRAW_PRIMITIVE_TRIANGLES && it == NVN_INDEX_TYPE_UNSIGNED_SHORT && n == 36);
    seen_ibuf_addr = ib; seen_base_v = bv;
}
static void cb_upd_ubo(NVNcommandBuffer *c, NVNbufferAddress a, size_t bsz, ptrdiff_t off, size_t usz, const void *d) {
    assert(c == live_cmd && bsz == 256 && off == 16 && *(const uint32_t *)d == 0x12345678u);
    seen_upd_addr = a; seen_upd_sz = usz;
}
static NVNboolean pg_init(NVNprogram *p, NVNdevice *d) {
    assert(p && d == live_dev);
    live_prog = p;
    return 1;
}
static void pg_fini(NVNprogram *p) { assert(p == live_prog); live_prog = NULL; }
static NVNboolean pg_set(NVNprogram *p, int n, const NVNshaderData *sd) {
    assert(p == live_prog && n == 1);
    seen_shader_data = sd[0].data;
    seen_shader_ctl = sd[0].control;
    return 1;
}
static void bs_set_func(NVNblendState *s, NVNblendFunc sr, NVNblendFunc dr, NVNblendFunc sa, NVNblendFunc da) {
    assert(((uintptr_t)s & 7) == 0);
    uint8_t vals[4] = {(uint8_t)sr, (uint8_t)dr, (uint8_t)sa, (uint8_t)da};
    memcpy(s, vals, 4);
}
static void bs_get_func(const NVNblendState *s, NVNblendFunc *sr, NVNblendFunc *dr, NVNblendFunc *sa, NVNblendFunc *da) {
    assert(((uintptr_t)s & 7) == 0);
    const uint8_t *v = (const uint8_t *)s;
    *sr = (NVNblendFunc)v[0]; *dr = (NVNblendFunc)v[1]; *sa = (NVNblendFunc)v[2]; *da = (NVNblendFunc)v[3];
}
static void cm_set(NVNchannelMaskState *s, int i, uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
    assert(i == 2);
    uint32_t m = (r ? 1u : 0u) | (g ? 2u : 0u) | (b ? 4u : 0u) | (a ? 8u : 0u);
    memcpy(s, &m, 4);
}
static void cm_get(const NVNchannelMaskState *s, int i, NVNboolean *r, NVNboolean *g, NVNboolean *b, NVNboolean *a) {
    assert(i == 2);
    uint32_t m = 0; memcpy(&m, s, 4);
    *r = (m & 1) != 0; *g = (m & 2) != 0; *b = (m & 4) != 0; *a = (m & 8) != 0;
}
static void va_set_fmt(NVNvertexAttribState *s, NVNformat f, ptrdiff_t off) {
    uint32_t v = ((uint32_t)f & 0xffu) | (((uint32_t)off & 0xffffu) << 8);
    memcpy(s, &v, 4);
}
static void va_get_fmt(const NVNvertexAttribState *s, NVNformat *f, ptrdiff_t *off) {
    uint32_t v = 0; memcpy(&v, s, 4);
    *f = (NVNformat)(v & 0xffu);
    *off = (ptrdiff_t)((v >> 8) & 0xffffu);
}
static void vs_set_stride(NVNvertexStreamState *s, ptrdiff_t st) {
    assert(((uintptr_t)s & 7) == 0);
    uint32_t v = (uint32_t)st;
    memcpy(s, &v, 4);
}
static ptrdiff_t vs_get_stride(const NVNvertexStreamState *s) {
    assert(((uintptr_t)s & 7) == 0);
    uint32_t v = 0; memcpy(&v, s, 4);
    return (ptrdiff_t)v;
}
static NVNtextureHandle dev_tex_h(const NVNdevice *d, int tid, int sid) {
    assert(d == live_dev);
    return (uint64_t)(uint32_t)tid | ((uint64_t)(uint32_t)sid << 20) | (1ull << 40);
}
static NVNseparateTextureHandle dev_septex_h(const NVNdevice *d, int tid) {
    assert(d == live_dev);
    return (NVNseparateTextureHandle){0x1234000000000000ull | (uint64_t)(uint32_t)tid};
}
static NVNboolean dev_clear_depth(NVNdevice *d, float depth) {
    assert(d == live_dev);
    seen_clear_depth = depth;
    return 1;
}
static void pm_dev_def(NVNdeviceBuilder *b) { memset(b, 0, sizeof *b); }
static NVNboolean pm_dev_init(NVNdevice *d, const NVNdeviceBuilder *b) { (void)b; live_dev = d; return 1; }
static PFNNVNGENERICFUNCPTRPROC pproc(const NVNdevice *d, const char *name) {
    (void)d;
    if (!strcmp(name, "nvnDeviceBuilderSetDefaults")) return (PFNNVNGENERICFUNCPTRPROC)pm_dev_def;
    if (!strcmp(name, "nvnDeviceInitialize")) return (PFNNVNGENERICFUNCPTRPROC)pm_dev_init;
    if (!strcmp(name, "nvnDeviceFinalize")) return (PFNNVNGENERICFUNCPTRPROC)finalize_dev;
    if (!strcmp(name, "nvnMemoryPoolBuilderSetDefaults")) return (PFNNVNGENERICFUNCPTRPROC)pm_def;
    if (!strcmp(name, "nvnMemoryPoolBuilderSetDevice")) return (PFNNVNGENERICFUNCPTRPROC)pm_dev;
    if (!strcmp(name, "nvnMemoryPoolBuilderSetStorage")) return (PFNNVNGENERICFUNCPTRPROC)pm_sto;
    if (!strcmp(name, "nvnMemoryPoolBuilderSetFlags")) return (PFNNVNGENERICFUNCPTRPROC)pm_flg;
    if (!strcmp(name, "nvnMemoryPoolInitialize")) return (PFNNVNGENERICFUNCPTRPROC)pm_init;
    if (!strcmp(name, "nvnMemoryPoolFinalize")) return (PFNNVNGENERICFUNCPTRPROC)pm_fini;
    if (!strcmp(name, "nvnMemoryPoolGetBufferAddress")) return (PFNNVNGENERICFUNCPTRPROC)pm_gpu;
    if (!strcmp(name, "nvnMemoryPoolMapVirtual")) return (PFNNVNGENERICFUNCPTRPROC)pm_map_virt;
    if (!strcmp(name, "nvnCommandBufferInitialize")) return (PFNNVNGENERICFUNCPTRPROC)cb_init;
    if (!strcmp(name, "nvnCommandBufferFinalize")) return (PFNNVNGENERICFUNCPTRPROC)cb_fini;
    if (!strcmp(name, "nvnCommandBufferBindUniformBuffer")) return (PFNNVNGENERICFUNCPTRPROC)cb_bind_ubo;
    if (!strcmp(name, "nvnCommandBufferClearDepthStencil")) return (PFNNVNGENERICFUNCPTRPROC)cb_clear_ds;
    if (!strcmp(name, "nvnCommandBufferSetViewport")) return (PFNNVNGENERICFUNCPTRPROC)cb_set_vp;
    if (!strcmp(name, "nvnCommandBufferDrawElementsBaseVertex")) return (PFNNVNGENERICFUNCPTRPROC)cb_draw_ebv;
    if (!strcmp(name, "nvnCommandBufferUpdateUniformBuffer")) return (PFNNVNGENERICFUNCPTRPROC)cb_upd_ubo;
    if (!strcmp(name, "nvnProgramInitialize")) return (PFNNVNGENERICFUNCPTRPROC)pg_init;
    if (!strcmp(name, "nvnProgramFinalize")) return (PFNNVNGENERICFUNCPTRPROC)pg_fini;
    if (!strcmp(name, "nvnProgramSetShaders")) return (PFNNVNGENERICFUNCPTRPROC)pg_set;
    if (!strcmp(name, "nvnBlendStateSetBlendFunc")) return (PFNNVNGENERICFUNCPTRPROC)bs_set_func;
    if (!strcmp(name, "nvnBlendStateGetBlendFunc")) return (PFNNVNGENERICFUNCPTRPROC)bs_get_func;
    if (!strcmp(name, "nvnChannelMaskStateSetChannelMask")) return (PFNNVNGENERICFUNCPTRPROC)cm_set;
    if (!strcmp(name, "nvnChannelMaskStateGetChannelMask")) return (PFNNVNGENERICFUNCPTRPROC)cm_get;
    if (!strcmp(name, "nvnVertexAttribStateSetFormat")) return (PFNNVNGENERICFUNCPTRPROC)va_set_fmt;
    if (!strcmp(name, "nvnVertexAttribStateGetFormat")) return (PFNNVNGENERICFUNCPTRPROC)va_get_fmt;
    if (!strcmp(name, "nvnVertexStreamStateSetStride")) return (PFNNVNGENERICFUNCPTRPROC)vs_set_stride;
    if (!strcmp(name, "nvnVertexStreamStateGetStride")) return (PFNNVNGENERICFUNCPTRPROC)vs_get_stride;
    if (!strcmp(name, "nvnDeviceGetTextureHandle")) return (PFNNVNGENERICFUNCPTRPROC)dev_tex_h;
    if (!strcmp(name, "nvnDeviceGetSeparateTextureHandle")) return (PFNNVNGENERICFUNCPTRPROC)dev_septex_h;
    if (!strcmp(name, "nvnDeviceRegisterFastClearDepth")) return (PFNNVNGENERICFUNCPTRPROC)dev_clear_depth;
    return NULL;
}
// The loader: the device's GetProcAddress, and nothing else. The host also asks it for a
// function its device lookup lacks (pool_proc in graphics.c); such a name gets NULL here.
static void *pboot(const char *name) {
    return strcmp(name, "nvnDeviceGetProcAddress") ? NULL : (void *)pproc;
}
static uint32_t pfind(A32Bindings *b, uint32_t ps, const char *name) {
    strcpy((char *)pheap + 64, name);
    uint32_t r[16] = {0, ARM32_HEAP_START + 64};
    assert(a32_call_nvn(b, ps, r, NULL) == 1 && r[0]);
    return slot(r[0]);
}
static void test_programs_and_states(void) {
    A32Bindings b = {0};
    b.map = pmap;
    strcpy((char *)pheap + 128, "nvnDeviceGetProcAddress");
    uint32_t r[16] = {ARM32_HEAP_START + 128};
    assert(a32_boot_nvn(&b, (void *)pboot, r) == 1);
    uint32_t ps = slot(r[0]);
    const uint32_t BASE = ARM32_HEAP_START;
    const uint32_t DBLD = BASE + 256, DEV = BASE + 512, PBLD = BASE + 16384, POOL = BASE + 17408;
    const uint32_t PROG = BASE + 18432, STO = BASE + 24576, CTL = BASE + 32768, SD = BASE + 36864;
    const uint32_t ST = BASE + 40960, SP = BASE + 45056;
    // Device + shader code pool (4 KiB at STO)
    uint32_t s_ddef = pfind(&b, ps, "nvnDeviceBuilderSetDefaults");
    uint32_t s_dinit = pfind(&b, ps, "nvnDeviceInitialize");
    r[0] = DBLD; assert(a32_call_nvn(&b, s_ddef, r, NULL) == 1);
    r[0] = DEV; r[1] = DBLD; assert(a32_call_nvn(&b, s_dinit, r, NULL) == 1 && r[0] == 1);
    uint32_t s_pbdef = pfind(&b, ps, "nvnMemoryPoolBuilderSetDefaults");
    uint32_t s_pbdev = pfind(&b, ps, "nvnMemoryPoolBuilderSetDevice");
    uint32_t s_pbsto = pfind(&b, ps, "nvnMemoryPoolBuilderSetStorage");
    uint32_t s_pinit = pfind(&b, ps, "nvnMemoryPoolInitialize");
    uint32_t s_pgpu = pfind(&b, ps, "nvnMemoryPoolGetBufferAddress");
    r[0] = PBLD; assert(a32_call_nvn(&b, s_pbdef, r, NULL) == 1);
    r[0] = PBLD; r[1] = DEV; assert(a32_call_nvn(&b, s_pbdev, r, NULL) == 1);
    r[0] = PBLD; r[1] = STO; r[2] = 4096; assert(a32_call_nvn(&b, s_pbsto, r, NULL) == 1);
    r[0] = POOL; r[1] = PBLD; assert(a32_call_nvn(&b, s_pinit, r, NULL) == 1 && r[0] == 1);
    r[0] = POOL; assert(a32_call_nvn(&b, s_pgpu, r, NULL) == 1 && r[0] == STO && r[1] == 0);
    // Program init + SetShaders with 0x850-byte NVN1 control section + pool GPU addr
    uint32_t s_prinit = pfind(&b, ps, "nvnProgramInitialize");
    uint32_t s_prset = pfind(&b, ps, "nvnProgramSetShaders");
    uint32_t s_prfini = pfind(&b, ps, "nvnProgramFinalize");
    r[0] = PROG; r[1] = DEV;
    assert(a32_call_nvn(&b, s_prinit, r, NULL) == 1 && r[0] == 1 && live_prog);
    uint32_t ctl_off = CTL - BASE, sd_off = SD - BASE;
    uint32_t own = 0x850, ncode = 128;
    memcpy(pheap + ctl_off + 0x20, &own, 4);
    memcpy(pheap + ctl_off + 0x704, &ncode, 4);
    uint64_t gdata = (uint64_t)(STO + 256);
    uint32_t gctl = CTL;
    memcpy(pheap + sd_off, &gdata, 8);
    memcpy(pheap + sd_off + 8, &gctl, 4);
    r[0] = PROG; r[1] = 1; r[2] = SD;
    assert(a32_call_nvn(&b, s_prset, r, NULL) == 1 && r[0] == 1);
    assert(seen_shader_data == (uintptr_t)(pheap + (STO - BASE) + 256) && seen_shader_ctl == pheap + ctl_off);
    r[0] = PROG;
    assert(a32_call_nvn(&b, s_prfini, r, NULL) == 1 && !live_prog);
    // BlendState 5-arg stack + 4B-aligned guest address (ST + 4)
    uint32_t s_bs_set = pfind(&b, ps, "nvnBlendStateSetBlendFunc");
    uint32_t s_bs_get = pfind(&b, ps, "nvnBlendStateGetBlendFunc");
    uint32_t da = 7; memcpy(pheap + (SP - BASE), &da, 4);
    r[0] = ST + 4; r[1] = 2; r[2] = 3; r[3] = 5; r[13] = SP;
    assert(a32_call_nvn(&b, s_bs_set, r, NULL) == 1);
    uint32_t da_ptr = ST + 112; memcpy(pheap + (SP - BASE), &da_ptr, 4);
    r[0] = ST + 4; r[1] = ST + 100; r[2] = ST + 104; r[3] = ST + 108; r[13] = SP;
    assert(a32_call_nvn(&b, s_bs_get, r, NULL) == 1);
    uint32_t out4[4]; memcpy(out4, pheap + (ST - BASE) + 100, 16);
    assert(out4[0] == 2 && out4[1] == 3 && out4[2] == 5 && out4[3] == 7);
    // ChannelMaskState 6-arg stack + 1-byte NVNboolean* outputs
    uint32_t s_cm_set = pfind(&b, ps, "nvnChannelMaskStateSetChannelMask");
    uint32_t s_cm_get = pfind(&b, ps, "nvnChannelMaskStateGetChannelMask");
    uint32_t ba[2] = {1, 0}; memcpy(pheap + (SP - BASE), ba, 8);
    r[0] = ST + 200; r[1] = 2; r[2] = 1; r[3] = 0; r[13] = SP;
    assert(a32_call_nvn(&b, s_cm_set, r, NULL) == 1);
    uint32_t ba_p[2] = {ST + 212, ST + 213}; memcpy(pheap + (SP - BASE), ba_p, 8);
    r[0] = ST + 200; r[1] = 2; r[2] = ST + 210; r[3] = ST + 211; r[13] = SP;
    assert(a32_call_nvn(&b, s_cm_get, r, NULL) == 1);
    assert(pheap[(ST - BASE) + 210] == 1 && pheap[(ST - BASE) + 211] == 0 &&
           pheap[(ST - BASE) + 212] == 1 && pheap[(ST - BASE) + 213] == 0);
    // VertexAttrib & VertexStream 32<->64 ptrdiff_t
    uint32_t s_va_set = pfind(&b, ps, "nvnVertexAttribStateSetFormat");
    uint32_t s_va_get = pfind(&b, ps, "nvnVertexAttribStateGetFormat");
    r[0] = ST + 300; r[1] = 55; r[2] = 24;
    assert(a32_call_nvn(&b, s_va_set, r, NULL) == 1);
    r[0] = ST + 300; r[1] = ST + 304; r[2] = ST + 308;
    assert(a32_call_nvn(&b, s_va_get, r, NULL) == 1);
    uint32_t vf = 0, vo = 0;
    memcpy(&vf, pheap + (ST - BASE) + 304, 4); memcpy(&vo, pheap + (ST - BASE) + 308, 4);
    assert(vf == 55 && vo == 24);
    uint32_t s_vs_set = pfind(&b, ps, "nvnVertexStreamStateSetStride");
    uint32_t s_vs_get = pfind(&b, ps, "nvnVertexStreamStateGetStride");
    r[0] = ST + 404; r[1] = 48;
    assert(a32_call_nvn(&b, s_vs_set, r, NULL) == 1);
    r[0] = ST + 404;
    assert(a32_call_nvn(&b, s_vs_get, r, NULL) == 1 && r[0] == 48);
    // Device handles (scalar u64 vs AAPCS32 sret) + VFP fast clear depth
    uint32_t s_th = pfind(&b, ps, "nvnDeviceGetTextureHandle");
    uint32_t s_sth = pfind(&b, ps, "nvnDeviceGetSeparateTextureHandle");
    uint32_t s_fcd = pfind(&b, ps, "nvnDeviceRegisterFastClearDepth");
    r[0] = DEV; r[1] = 10; r[2] = 20;
    assert(a32_call_nvn(&b, s_th, r, NULL) == 1);
    uint64_t th = (uint64_t)r[0] | ((uint64_t)r[1] << 32);
    assert(th == (10ull | (20ull << 20) | (1ull << 40)));
    r[0] = ST + 500; r[1] = DEV; r[2] = 99;
    assert(a32_call_nvn(&b, s_sth, r, NULL) == 1 && r[0] == ST + 500);
    uint64_t sth = 0; memcpy(&sth, pheap + (ST - BASE) + 500, 8);
    assert(sth == (0x1234000000000000ull | 99ull));
    uint8_t vfp[16] = {0}; float fd = 0.5f; memcpy(vfp, &fd, 4);
    r[0] = DEV;
    assert(a32_call_nvn(&b, s_fcd, r, vfp) == 1 && r[0] == 1 && seen_clear_depth == 0.5f);
    // Virtual pool + MapVirtual (20B ARM32 -> 40B host) + command recording with GPU addr translation
    const uint32_t VPOOL = BASE + 19456, CMD = BASE + 20480;
    uint32_t s_pbflg = pfind(&b, ps, "nvnMemoryPoolBuilderSetFlags");
    uint32_t s_mvirt = pfind(&b, ps, "nvnMemoryPoolMapVirtual");
    r[0] = PBLD; assert(a32_call_nvn(&b, s_pbdef, r, NULL) == 1);
    r[0] = PBLD; r[1] = DEV; assert(a32_call_nvn(&b, s_pbdev, r, NULL) == 1);
    r[0] = PBLD; r[1] = 0; r[2] = 4096; assert(a32_call_nvn(&b, s_pbsto, r, NULL) == 1);
    r[0] = PBLD; r[1] = NVN_MEMORY_POOL_FLAGS_VIRTUAL; assert(a32_call_nvn(&b, s_pbflg, r, NULL) == 1);
    r[0] = VPOOL; r[1] = PBLD; assert(a32_call_nvn(&b, s_pinit, r, NULL) == 1 && r[0] == 1);
    r[0] = VPOOL; assert(a32_call_nvn(&b, s_pgpu, r, NULL) == 1);
    uint64_t vgpu = (uint64_t)r[0] | ((uint64_t)r[1] << 32);
    assert(vgpu == 0x0000000100000000ull);
    uint32_t req[10] = {POOL, 0, 0, 0, 0, 0, 4096, 0, 0, 0};
    memcpy(pheap + (ST - BASE) + 600, req, sizeof req);
    r[0] = VPOOL; r[1] = 1; r[2] = ST + 600;
    assert(a32_call_nvn(&b, s_mvirt, r, NULL) == 1 && r[0] == 1);
    uint32_t s_cbinit = pfind(&b, ps, "nvnCommandBufferInitialize");
    uint32_t s_ubo = pfind(&b, ps, "nvnCommandBufferBindUniformBuffer");
    uint32_t s_cds = pfind(&b, ps, "nvnCommandBufferClearDepthStencil");
    uint32_t s_vp = pfind(&b, ps, "nvnCommandBufferSetViewport");
    uint32_t s_ebv = pfind(&b, ps, "nvnCommandBufferDrawElementsBaseVertex");
    uint32_t s_upd = pfind(&b, ps, "nvnCommandBufferUpdateUniformBuffer");
    r[0] = CMD; r[1] = DEV; assert(a32_call_nvn(&b, s_cbinit, r, NULL) == 1 && r[0] == 1 && live_cmd);
    // BindUniformBuffer(cmd, FRAGMENT, 2, vgpu + 64, 256): addr at [sp+0..+7], size at [sp+8]
    uint64_t ubo_g = vgpu + 64; uint32_t ubo_sz = 256;
    memcpy(pheap + (SP - BASE), &ubo_g, 8);
    memcpy(pheap + (SP - BASE) + 8, &ubo_sz, 4);
    r[0] = CMD; r[1] = NVN_SHADER_STAGE_FRAGMENT; r[2] = 2; r[3] = 0; r[13] = SP;
    assert(a32_call_nvn(&b, s_ubo, r, NULL) == 1);
    assert(seen_ubo_addr == (uintptr_t)(pheap + (STO - BASE) + 64) && seen_ubo_sz == 256);
    // ClearDepthStencil(cmd, 1.0f, 1, 0x10, 0xff)
    float d1 = 1.0f; memcpy(vfp, &d1, 4);
    r[0] = CMD; r[1] = 1; r[2] = 0x10; r[3] = 0xff;
    assert(a32_call_nvn(&b, s_cds, r, vfp) == 1 && seen_clear_ds == 1.0f);
    // SetViewport(cmd, 10, 20, 1280, 720)
    uint32_t vph = 720; memcpy(pheap + (SP - BASE), &vph, 4);
    r[0] = CMD; r[1] = 10; r[2] = 20; r[3] = 1280; r[13] = SP;
    assert(a32_call_nvn(&b, s_vp, r, NULL) == 1 && seen_vp_h == 720);
    // DrawElementsBaseVertex(cmd, TRIANGLES, U16, 36, STO+128, -4)
    uint64_t ib_g = STO + 128; int32_t bv = -4;
    memcpy(pheap + (SP - BASE), &ib_g, 8); memcpy(pheap + (SP - BASE) + 8, &bv, 4);
    r[0] = CMD; r[1] = NVN_DRAW_PRIMITIVE_TRIANGLES; r[2] = NVN_INDEX_TYPE_UNSIGNED_SHORT; r[3] = 36; r[13] = SP;
    assert(a32_call_nvn(&b, s_ebv, r, NULL) == 1);
    assert(seen_ibuf_addr == (uintptr_t)(pheap + (STO - BASE) + 128) && seen_base_v == -4);
    // UpdateUniformBuffer(cmd, vgpu+64, 256, 16, 4, data)
    uint32_t payload = 0x12345678u; memcpy(pheap + (ST - BASE) + 700, &payload, 4);
    uint32_t upd_stk[4] = {256, 16, 4, ST + 700}; memcpy(pheap + (SP - BASE), upd_stk, sizeof upd_stk);
    r[0] = CMD; r[1] = 0; r[2] = (uint32_t)ubo_g; r[3] = (uint32_t)(ubo_g >> 32); r[13] = SP;
    assert(a32_call_nvn(&b, s_upd, r, NULL) == 1);
    assert(seen_upd_addr == (uintptr_t)(pheap + (STO - BASE) + 64) && seen_upd_sz == 4);
    a32_close_pools(&b);
    assert(!live_dev && !live_prog && !live_cmd);
    puts("PASS NVN program/state/virtual-pool/MapVirtual/command-recording bridges");
}
