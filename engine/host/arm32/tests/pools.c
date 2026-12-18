// Focused host test. No game package, renderer, device or driver required.
#include "../runtime.c"
#include "../../../gfx/nvn/nvn_protos.h"
#include "../../../gfx/nvn/nvn_obj.h"
#include <assert.h>

enum { HEAP = ARM32_HEAP_START, DEV_BUILDER = HEAP + 128, DEVICE = HEAP + 16388, BUILDER = HEAP + 256,
       COPY = HEAP + 512, POOL = HEAP + 1024, STORAGE = HEAP + 65536, SIZE = 32768 };
static unsigned created, finalized, ranges;
static int fail_init, bad_map;
static NVNdevice *live_dev;
static NVNmemoryPool *live;
static NVNmemoryPool *virtual_live;
static int virtual_builder, map_calls;
static void *storage_ptr;
uint64_t a32_entropy64(void) { return 1; }
uint64_t a32_system_tick(void) { return 1; }
void *a32_find_host(const char *name) { (void)name; return NULL; }
void a32_guest_write_prepare(void *addr, size_t len) { (void)addr; (void)len; }
void a32_thread_fault_init(void) {}

static void dev_defaults(NVNdeviceBuilder *b) { memset(b, 0, sizeof *b); }
static NVNboolean dev_init(NVNdevice *d, const NVNdeviceBuilder *b) {
    (void)b;
    assert(d && (void *)d != active->host->window + DEVICE && !live_dev);
    live_dev = d;
    return 1;
}
static void dev_fini(NVNdevice *d) {
    assert(live_dev == d);
    live_dev = NULL;
}
static void defaults(NVNmemoryPoolBuilder *b) { b->reserved[0] = 1; }
static void device(NVNmemoryPoolBuilder *b, NVNdevice *dev) {
    assert(b->reserved[0] == 1 && dev == live_dev);
    b->reserved[0] = 2;
}
static void storage(NVNmemoryPoolBuilder *b, void *mem, size_t bytes) {
    assert(b->reserved[0] == 2 && bytes == SIZE);
    if (virtual_builder) assert(!mem);
    else {
        assert(mem == active->host->window + STORAGE);
        storage_ptr = mem;
    }
    b->reserved[0] = 3;
}
static void flags(NVNmemoryPoolBuilder *b, int f) {
    assert(b->reserved[0] == 3 && f == (virtual_builder ? NVN_MEMORY_POOL_FLAGS_VIRTUAL : 0x24));
    b->reserved[0] = 4;
}
static NVNboolean initialize(NVNmemoryPool *p, const NVNmemoryPoolBuilder *b) {
    if (virtual_builder) {
        assert(b->reserved[0] == 4 && !virtual_live && live);
        virtual_live = p;
        *(pool_t *)p = (pool_t){.size=SIZE, .vp=(struct vpool *)(void *)p};
        return 1;
    }
    assert(b->reserved[0] == 4 && (void *)p != active->host->window + POOL && !live);
    if (fail_init) return 0;
    memset(p, 0x55, sizeof *p);
    live = p;
    ++created;
    return 1;
}
static void finish(NVNmemoryPool *p) {
    if (p == virtual_live) { virtual_live = NULL; return; }
    assert(live == p && p->reserved[0] == 0x55);
    live = NULL;
    ++finalized;
}
static NVNboolean map_virtual(NVNmemoryPool *p, int n, const NVNmappingRequest *r) {
    assert(p == virtual_live && r && (n == 1 || n == 2));
    NVNmemoryPool *phys;
    memcpy(&phys, r, sizeof phys);
    assert(phys == live);
    ++map_calls;
    // A batch must retain the reservation. A single whole-pool mapping
    // without prior users must leave the choice to PN's first-map logic.
    assert(((pool_t *)p)->vmode == (n == 2 ? 2 : 0));
    return 1;
}
static void *mapped(const NVNmemoryPool *p) {
    assert(live == p);
    return bad_map ? (void *)&live : storage_ptr;
}
static NVNbufferAddress address(const NVNmemoryPool *p) { return (uintptr_t)mapped(p); }
static size_t size_of_pool(const NVNmemoryPool *p) { assert(live == p); return SIZE; }
static NVNmemoryPoolFlags get_flags(const NVNmemoryPool *p) { assert(live == p); return 0x24; }
static void flush(const NVNmemoryPool *p, ptrdiff_t off, size_t n) {
    assert(live == p && off == SIZE-16 && n == 16);
    ++ranges;
}
static NVNsamplerPool *sampler;
static NVNtexturePool *texture;
static int fail_descriptor;
static void device_query(const NVNdevice *dev, NVNdeviceInfo what, int *out) {
    assert(!dev);
    switch (what) {
    case NVN_DEVICE_INFO_TEXTURE_DESCRIPTOR_SIZE: *out = 64; return;
    case NVN_DEVICE_INFO_SAMPLER_DESCRIPTOR_SIZE: *out = 32; return;
    case NVN_DEVICE_INFO_MAX_TEXTURE_POOL_SIZE: *out = 1024; return;
    case NVN_DEVICE_INFO_MAX_SAMPLER_POOL_SIZE: *out = 512; return;
    default: abort();
    }
}
static NVNboolean init_sampler(NVNsamplerPool *s, const NVNmemoryPool *p, ptrdiff_t off, int count) {
    assert(!sampler && p == live && off == 0 && count == 512);
    if (fail_descriptor) return 0;
    sampler = s;
    memset(s, 0x5a, sizeof *s);
    return 1;
}
static NVNboolean init_texture(NVNtexturePool *t, const NVNmemoryPool *p, ptrdiff_t off, int count) {
    assert(!texture && p == live && off == 16384 && count == 256);
    texture = t;
    memset(t, 0x6b, sizeof *t);
    return 1;
}
static void end_sampler(NVNsamplerPool *s) {
    assert(live && sampler == s && s->reserved[0] == 0x5a);
    sampler = NULL;
}
static void end_texture(NVNtexturePool *t) {
    assert(live && texture == t && t->reserved[0] == 0x6b);
    texture = NULL;
}
static unsigned registrations;
static void sampler_defaults(NVNsamplerBuilder *b) {
    samp_builder_t *t = (samp_builder_t *)b;
    assert(!t->dev);
    memset(&t->p, 0, sizeof t->p);
    t->p.aniso = 1;
}
static void sampler_device(NVNsamplerBuilder *b, NVNdevice *device_ptr) {
    assert(device_ptr == live_dev);
    ((samp_builder_t *)b)->dev = device_ptr;
}
static void sampler_clamp(NVNsamplerBuilder *b, float lo, float hi) {
    assert(lo == -1.25f && hi == 3.5f);
    // Verify NVN host calls do not hold the kernel/SVC mutex (h->lock).
    assert(pthread_mutex_trylock(&active->host->lock) == 0);
    pthread_mutex_unlock(&active->host->lock);
    ((samp_builder_t *)b)->p.lod_min = lo;
    ((samp_builder_t *)b)->p.lod_max = hi;
}
static void sampler_border(NVNsamplerBuilder *b, const float *color) {
    memcpy(((samp_builder_t *)b)->p.border, color, 16);
}
static void check_settings(const NVNsamplerBuilder *b) {
    const samp_builder_t *t = (const samp_builder_t *)b;
    assert(t->dev == live_dev);
    assert(t->p.lod_min == -1.25f && t->p.lod_max == 3.5f && t->p.aniso == 1);
    assert(t->p.border[3] == 0.75f);
}
static NVNboolean make_sampler(NVNsampler *s, const NVNsamplerBuilder *b) {
    check_settings(b);
    memset(s, 0, active->host->bindings.sdk_major == 8 ? 96 : 48);
    samp_t *t = (samp_t *)s;
    t->magic = MAGIC('S','M','P',0);
    t->p = ((const samp_builder_t *)b)->p;
    return 1;
}
static void drop_sampler(NVNsampler *s) { ((samp_t *)s)->magic = 0; }
static void reg_object(const NVNsamplerPool *p, int i, const NVNsampler *s) {
    assert(p == sampler && i == 511 && ((const samp_t *)s)->p.lod_min == -1.25f);
    ++registrations;
}
static void reg_builder(const NVNsamplerPool *p, int i, const NVNsamplerBuilder *b) {
    assert(p == sampler && i == 256);
    check_settings(b);
    ++registrations;
}
static NVNqueue *live_queue;
static int fail_queue;
static unsigned queue_flushes, queue_finishes, queue_resets, queue_finalized;
static void qb_defaults(NVNqueueBuilder *b) {
    queue_builder_t *q = (queue_builder_t *)b;
    NVNdevice *d = q->dev;
    memset(q, 0, sizeof *q);
    q->dev = d;
    q->cmd_sz = 65536; q->comp_sz = 262144; q->ctl_sz = 16384; q->flush = 4096;
}
static void qb_device(NVNqueueBuilder *b, NVNdevice *d) { ((queue_builder_t *)b)->dev = d; }
static void qb_flags(NVNqueueBuilder *b, int f) { ((queue_builder_t *)b)->flags = (uint32_t)f; }
static void qb_cmd(NVNqueueBuilder *b, size_t n) { ((queue_builder_t *)b)->cmd_sz = n; }
static void qb_comp(NVNqueueBuilder *b, size_t n) { ((queue_builder_t *)b)->comp_sz = n; }
static void qb_ctl(NVNqueueBuilder *b, size_t n) { ((queue_builder_t *)b)->ctl_sz = n; }
static void qb_flush(NVNqueueBuilder *b, size_t n) { ((queue_builder_t *)b)->flush = n; }
static void qb_mem(NVNqueueBuilder *b, void *m, size_t n) {
    ((queue_builder_t *)b)->mem = m;
    ((queue_builder_t *)b)->mem_sz = n;
}
static size_t qb_get_size(const NVNqueueBuilder *b) {
    const queue_builder_t *q = (const queue_builder_t *)b;
    return (q->cmd_sz + q->comp_sz + q->ctl_sz + 4095) & ~(size_t)4095;
}
static NVNboolean q_init(NVNqueue *q, const NVNqueueBuilder *b) {
    const queue_builder_t *qb = (const queue_builder_t *)b;
    assert(qb->dev == live_dev && q && !live_queue);
    if (fail_queue) return 0;
    memset(q, 0x3c, sizeof *q);
    live_queue = q;
    return 1;
}
static void q_fini(NVNqueue *q) {
    assert(live_dev && live_queue == q && q->reserved[0] == 0x3c);
    live_queue = NULL;
    ++queue_finalized;
}
static void q_flush(NVNqueue *q) { assert(live_queue == q); ++queue_flushes; }
static void q_reset(NVNqueue *q) { assert(live_queue == q); ++queue_resets; }
static void q_label(NVNqueue *q, const char *s) { assert(live_queue == q && !s); }
static NVNqueueGetErrorResult q_err(NVNqueue *q, NVNqueueErrorInfo *info) {
    assert(live_queue == q);
    if (info) memset(info, 0, sizeof *info);
    return NVN_QUEUE_GET_ERROR_RESULT_GPU_NO_ERROR;
}
static void q_finish(NVNqueue *q) {
    (void)q;
    // Blocking finish must run with neither gfx_lock nor kernel h->lock held.
    assert(gfx_trywrlock(active->host) == 0);
    gfx_wrunlock(active->host);
    assert(pthread_mutex_trylock(&active->host->lock) == 0);
    pthread_mutex_unlock(&active->host->lock);
    ++queue_finishes;
}
static NVNtexture *live_tex[2];
static unsigned tex_inits, tex_finis, tex_regs;
static NVNwindow *live_win;
static int win_dummy;
static unsigned win_finis;
static void tb_defaults(NVNtextureBuilder *b) {
    tex_builder_t *t = (tex_builder_t *)b;
    NVNdevice *d = t->dev;
    memset(t, 0, sizeof *t);
    t->dev = d;
    t->d.target = NVN_TEXTURE_TARGET_2D;
    t->d.width = t->d.height = t->d.depth = t->d.levels = 1;
}
static void tb_flags(NVNtextureBuilder *b, int f) { ((tex_builder_t *)b)->d.flags = (uint32_t)f; }
static void tb_size2d(NVNtextureBuilder *b, int w, int h) {
    ((tex_builder_t *)b)->d.width = (uint32_t)w;
    ((tex_builder_t *)b)->d.height = (uint32_t)h;
    ((tex_builder_t *)b)->d.depth = 1;
}
static void tb_format(NVNtextureBuilder *b, NVNformat f) { ((tex_builder_t *)b)->d.format = (uint32_t)f; }
static void tb_swizzle(NVNtextureBuilder *b, NVNtextureSwizzle r, NVNtextureSwizzle g,
                       NVNtextureSwizzle bl, NVNtextureSwizzle a) {
    tex_builder_t *t = (tex_builder_t *)b;
    t->set_swz = 1;
    t->swz = (uint16_t)((r & 7) | (g & 7) << 3 | (bl & 7) << 6 | (a & 7) << 9);
}
static size_t tb_size(const NVNtextureBuilder *b) {
    const tex_builder_t *t = (const tex_builder_t *)b;
    return (size_t)t->d.width * (size_t)t->d.height * 4u;
}
static size_t tb_align(const NVNtextureBuilder *b) { (void)b; return 512; }
static NVNboolean t_init(NVNtexture *t, const NVNtextureBuilder *b) {
    const tex_builder_t *tb = (const tex_builder_t *)b;
    assert(tb->dev == live_dev && tb->pool == (pool_t *)live);
    tex_t *o = (tex_t *)t;
    memset(o, 0, sizeof *o);
    o->magic = MAGIC('T', 'E', 'X', 0);
    o->d = tb->d;
    o->pool = tb->pool;
    o->off = tb->off;
    o->set_swz = tb->set_swz;
    o->swz = tb->swz;
    o->L.size = tb_size(b);
    o->mem = (uint8_t *)storage_ptr + tb->off;
    live_tex[tex_inits < 2 ? tex_inits : 1] = t;
    ++tex_inits;
    return 1;
}
static void t_fini(NVNtexture *t) {
    assert(live_dev && live && ((tex_t *)t)->magic == MAGIC('T', 'E', 'X', 0));
    ((tex_t *)t)->magic = 0;
    ++tex_finis;
}
static int t_width(const NVNtexture *t) { return (int)((const tex_t *)t)->d.width; }
static int t_height(const NVNtexture *t) { return (int)((const tex_t *)t)->d.height; }
static NVNtextureAddress t_addr(const NVNtexture *t) {
    return (NVNtextureAddress)(uintptr_t)((const tex_t *)t)->mem;
}
static void t_get_swz(const NVNtexture *t, NVNtextureSwizzle *r, NVNtextureSwizzle *g,
                      NVNtextureSwizzle *bl, NVNtextureSwizzle *a) {
    unsigned s = ((const tex_t *)t)->swz;
    if (r) *r = (NVNtextureSwizzle)(s & 7);
    if (g) *g = (NVNtextureSwizzle)((s >> 3) & 7);
    if (bl) *bl = (NVNtextureSwizzle)((s >> 6) & 7);
    if (a) *a = (NVNtextureSwizzle)((s >> 9) & 7);
}
static void tv_defaults(NVNtextureView *v) { memset(v, 0, sizeof(view_t)); }
static void tv_swizzle(NVNtextureView *v, NVNtextureSwizzle r, NVNtextureSwizzle g,
                       NVNtextureSwizzle bl, NVNtextureSwizzle a) {
    view_t *w = (view_t *)v;
    w->set_swizzle = 1;
    w->swz[0] = (uint8_t)r; w->swz[1] = (uint8_t)g; w->swz[2] = (uint8_t)bl; w->swz[3] = (uint8_t)a;
}
static void tp_reg(const NVNtexturePool *p, int id, const NVNtexture *t, const NVNtextureView *v) {
    if (!t) { assert(p == texture && id == 254 && !v); ++tex_regs; return; }
    assert(p == texture && id == 255 && ((const tex_t *)t)->magic == MAGIC('T', 'E', 'X', 0));
    if (v) assert(((const view_t *)v)->swz[3] == 5);
    ++tex_regs;
}
static void wb_defaults(NVNwindowBuilder *b) {
    win_builder_t *w = (win_builder_t *)b;
    NVNdevice *d = w->dev;
    memset(w, 0, sizeof *w);
    w->dev = d; w->interval = 1;
}
static void wb_device(NVNwindowBuilder *b, NVNdevice *d) { ((win_builder_t *)b)->dev = d; }
static void wb_native(NVNwindowBuilder *b, NVNnativeWindow nw) { ((win_builder_t *)b)->native = nw; }
static void wb_textures(NVNwindowBuilder *b, int n, NVNtexture *const *t) {
    win_builder_t *w = (win_builder_t *)b;
    w->ntex = n;
    for (int i = 0; i < n; ++i) w->tex[i] = t[i];
}
static void wb_interval(NVNwindowBuilder *b, int v) { ((win_builder_t *)b)->interval = v; }
static NVNboolean w_init(NVNwindow *w, const NVNwindowBuilder *b) {
    const win_builder_t *wb = (const win_builder_t *)b;
    assert(wb->dev == live_dev && wb->native == &win_dummy && wb->ntex == 2);
    assert(wb->tex[0] == live_tex[0] && wb->tex[1] == live_tex[1] && wb->interval == 2);
    win_t *o = (win_t *)w;
    memset(o, 0, sizeof *o);
    o->magic = MAGIC('W', 'I', 'N', 'D');
    o->native = wb->native; o->ntex = wb->ntex; o->interval = wb->interval;
    memcpy(o->tex, wb->tex, sizeof o->tex);
    live_win = w;
    return 1;
}
static void w_fini(NVNwindow *w) {
    assert(live_dev && live_win == w && ((win_t *)w)->magic == MAGIC('W', 'I', 'N', 'D'));
    ((win_t *)w)->magic = 0;
    live_win = NULL;
    ++win_finis;
}
static void w_set_crop(NVNwindow *w, int x, int y, int ww, int hh) {
    win_t *o = (win_t *)w;
    o->crop[0] = x; o->crop[1] = y; o->crop[2] = ww; o->crop[3] = hh;
}
static void w_get_crop(const NVNwindow *w, NVNrectangle *r) {
    const win_t *o = (const win_t *)w;
    r->x = o->crop[0]; r->y = o->crop[1]; r->width = o->crop[2]; r->height = o->crop[3];
}
static int w_get_itv(const NVNwindow *w) { return ((const win_t *)w)->interval; }
static NVNsync *live_sync;
static unsigned sync_inits, sync_finis, sync_fences, sync_qwaits, sync_waits;
static unsigned win_acqs, q_acqs, presents;
static NVNboolean s_init(NVNsync *s, NVNdevice *d) {
    assert(s && d == live_dev);
    *(sync_t *)s = (sync_t){MAGIC('S','Y','N','C'), 0, 0};
    live_sync = s;
    ++sync_inits;
    return 1;
}
static void s_fini(NVNsync *s) {
    assert(s && ((sync_t *)s)->magic == MAGIC('S','Y','N','C'));
    ((sync_t *)s)->magic = 0;
    if (live_sync == s) live_sync = NULL;
    ++sync_finis;
}
static void s_label(NVNsync *s, const char *l) { assert(s == live_sync && !l); }
static void q_fence_sync(NVNqueue *q, NVNsync *s, NVNsyncCondition c, int f) {
    assert(q == live_queue && s == live_sync && c == 1 && f == 2);
    ((sync_t *)s)->fenced = 1;
    ((sync_t *)s)->fence = 0x55aa1234ull;
    ++sync_fences;
}
static NVNboolean q_wait_sync(NVNqueue *q, const NVNsync *s) {
    assert(q == live_queue && s == live_sync && ((const sync_t *)s)->fence == 0x55aa1234ull);
    ++sync_qwaits;
    return 1;
}
static NVNsyncWaitResult s_wait(const NVNsync *s, uint64_t timeout) {
    assert(s && ((const sync_t *)s)->magic == MAGIC('S','Y','N','C') &&
           ((const sync_t *)s)->fence == 0x55aa1234ull);
    assert(timeout == 0x0123456789abcdefull);
    assert(gfx_trywrlock(active->host) == 0);
    gfx_wrunlock(active->host);
    assert(pthread_mutex_trylock(&active->host->lock) == 0);
    pthread_mutex_unlock(&active->host->lock);
    ++sync_waits;
    return NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED;
}
static NVNwindowAcquireTextureResult w_acq(NVNwindow *w, NVNsync *s, int *idx) {
    assert(w == live_win && s == live_sync && idx);
    assert(gfx_trywrlock(active->host) == 0);
    gfx_wrunlock(active->host);
    assert(pthread_mutex_trylock(&active->host->lock) == 0);
    pthread_mutex_unlock(&active->host->lock);
    ((sync_t *)s)->fenced = 2;
    *idx = 1;
    ++win_acqs;
    return NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_SUCCESS;
}
static NVNqueueAcquireTextureResult q_acq(NVNqueue *q, NVNwindow *w, int *idx) {
    assert(q == live_queue && w == live_win && idx);
    assert(gfx_trywrlock(active->host) == 0);
    gfx_wrunlock(active->host);
    assert(pthread_mutex_trylock(&active->host->lock) == 0);
    pthread_mutex_unlock(&active->host->lock);
    *idx = 0;
    ++q_acqs;
    return (NVNqueueAcquireTextureResult)0;
}
static void q_present(NVNqueue *q, NVNwindow *w, int idx) {
    assert(q == live_queue && w == live_win && idx == 1);
    ++presents;
}
typedef struct { NVNdevice *dev; const NVNmemoryPool *pool; ptrdiff_t off; size_t size; } mock_buf_b;
typedef struct { uint32_t magic; const NVNmemoryPool *pool; ptrdiff_t off; size_t size; } mock_buf;
static NVNbuffer *live_buf;
static unsigned buf_inits, buf_finis, buf_flushes;
static void bb_defaults(NVNbufferBuilder *b) {
    mock_buf_b *m = (mock_buf_b *)b;
    NVNdevice *d = m->dev;
    memset(m, 0, sizeof *m);
    m->dev = d;
}
static void bb_device(NVNbufferBuilder *b, NVNdevice *d) { ((mock_buf_b *)b)->dev = d; }
static void bb_storage(NVNbufferBuilder *b, NVNmemoryPool *p, ptrdiff_t off, size_t n) {
    mock_buf_b *m = (mock_buf_b *)b;
    m->pool = p; m->off = off; m->size = n;
}
static NVNboolean b_init(NVNbuffer *buf, const NVNbufferBuilder *b) {
    const mock_buf_b *m = (const mock_buf_b *)b;
    assert(buf && m->dev == live_dev && m->pool == live && m->off == 4096 && m->size == 8192);
    *(mock_buf *)buf = (mock_buf){MAGIC('B','U','F',0), m->pool, m->off, m->size};
    live_buf = buf;
    ++buf_inits;
    return 1;
}
static void b_fini(NVNbuffer *buf) {
    assert(buf && ((mock_buf *)buf)->magic == MAGIC('B','U','F',0));
    ((mock_buf *)buf)->magic = 0;
    if (live_buf == buf) live_buf = NULL;
    ++buf_finis;
}
static void b_label(NVNbuffer *buf, const char *l) { assert(buf == live_buf && !l); }
static void *b_map(const NVNbuffer *buf) {
    assert(buf == live_buf);
    return (uint8_t *)storage_ptr + ((const mock_buf *)buf)->off;
}
static NVNbufferAddress b_addr(const NVNbuffer *buf) { return (uintptr_t)b_map(buf); }
static void b_flush(const NVNbuffer *buf, ptrdiff_t off, size_t n) {
    assert(buf == live_buf && off == 64 && n == 128);
    ++buf_flushes;
}
static uint64_t b_dbg_id(const NVNbuffer *buf) { assert(buf == live_buf); return 0x1122334455667788ull; }
static NVNevent *live_ev;
static unsigned ev_inits, ev_finis;
static void eb_defaults(NVNeventBuilder *b) { memset(b, 0, sizeof(ev_builder_t)); }
static void eb_storage(NVNeventBuilder *b, const NVNmemoryPool *p, int64_t off) {
    *(ev_builder_t *)b = (ev_builder_t){(const pool_t *)p, off};
}
static NVNboolean e_init(NVNevent *e, const NVNeventBuilder *b) {
    const ev_builder_t *s = (const ev_builder_t *)b;
    assert(e && (const NVNmemoryPool *)s->pool == live && s->off == 256);
    *(ev_t *)e = (ev_t){MAGIC('E','V','N','T'), (volatile uint32_t *)((uint8_t *)storage_ptr + s->off), NULL, s->off};
    live_ev = e;
    ++ev_inits;
    return 1;
}
static void e_fini(NVNevent *e) {
    assert(e && ((ev_t *)e)->magic == MAGIC('E','V','N','T'));
    ((ev_t *)e)->magic = 0;
    if (live_ev == e) live_ev = NULL;
    ++ev_finis;
}
static uint32_t e_val(const NVNevent *e) { assert(e == live_ev); return *((const ev_t *)e)->val; }
static void e_sig(NVNevent *e, NVNeventSignalMode m, uint32_t v) {
    assert(e == live_ev);
    if (m == NVN_EVENT_SIGNAL_MODE_ADD) *((ev_t *)e)->val += v;
    else *((ev_t *)e)->val = v;
}
static NVNcommandBuffer *live_cmd;
static unsigned cmd_inits, cmd_finis, cmd_calls, cmd_copies, cmd_submits, cmd_oom_cbs;
static int cmd_trigger_oom, cmd_use_host_seg;
static uint8_t host_seg_buf[256];
static NVNcommandHandle expected_handles[12];
static int expected_handle_n;
static NVNboolean c_init(NVNcommandBuffer *c, NVNdevice *d) {
    assert(c && d == live_dev);
    memset(c, 0, sizeof(cmd_t));
    ((cmd_t *)c)->magic = MAGIC('C','M','D','B');
    ((cmd_t *)c)->dev = d;
    live_cmd = c;
    ++cmd_inits;
    return 1;
}
static void c_fini(NVNcommandBuffer *c) {
    assert(c && ((cmd_t *)c)->magic == MAGIC('C','M','D','B'));
    ((cmd_t *)c)->magic = 0;
    if (live_cmd == c) live_cmd = NULL;
    ++cmd_finis;
}
static void c_label(NVNcommandBuffer *c, const char *l) { assert(c == live_cmd && !l); }
static void c_draw(NVNcommandBuffer *c, NVNdrawPrimitive mode, int first, int count) {
    assert(c == live_cmd && (int)mode == 4 && first == 0 && count == 3);
}
static void c_enable(NVNcommandBuffer *c, uint32_t enabled) {
    assert(c == live_cmd && enabled <= 1);
}
static void c_condition(NVNcommandBuffer *c, NVNconditionalRenderMode mode, NVNbufferAddress addr) {
    assert(c == live_cmd && !mode && addr == (uintptr_t)storage_ptr + 32);
}
static void c_set_cb(NVNcommandBuffer *c, PFNNVNCOMMANDBUFFERMEMORYCALLBACKPROC cb) { ((cmd_t *)c)->cb = cb; }
static void c_set_cbdata(NVNcommandBuffer *c, void *d) { ((cmd_t *)c)->cb_data = d; }
static void c_add_cmd(NVNcommandBuffer *c, const NVNmemoryPool *p, ptrdiff_t off, size_t n) {
    assert(c == live_cmd);
    cmd_t *o = (cmd_t *)c;
    if (!p) { o->cur = host_seg_buf; o->end = host_seg_buf + sizeof host_seg_buf; o->used = 0; return; }
    assert(p == live);
    o->cur = (uint8_t *)storage_ptr + off;
    o->end = o->cur + n;
    o->used = 0;
}
static void c_add_ctl(NVNcommandBuffer *c, void *m, size_t n) {
    assert(c == live_cmd && m);
    ((cmd_t *)c)->ctl_size = n;
}
static size_t c_cmd_used(const NVNcommandBuffer *c) { return (size_t)((const cmd_t *)c)->used; }
static size_t c_cmd_free(const NVNcommandBuffer *c) {
    const cmd_t *o = (const cmd_t *)c;
    return o->cur && o->end > o->cur ? (size_t)(o->end - o->cur) : 0;
}
static size_t c_cmd_size(const NVNcommandBuffer *c) { return c_cmd_used(c) + c_cmd_free(c); }
static size_t c_ctl_size(const NVNcommandBuffer *c) { return ((const cmd_t *)c)->ctl_size; }
static size_t c_ctl_used(const NVNcommandBuffer *c) { (void)c; return 0; }
static void c_begin(NVNcommandBuffer *c) { ((cmd_t *)c)->recording = 2; }
static NVNboolean c_is_rec(const NVNcommandBuffer *c) { return ((const cmd_t *)c)->recording != 0; }
static NVNcommandHandle c_end(NVNcommandBuffer *c) {
    cmd_t *o = (cmd_t *)c;
    if (cmd_trigger_oom && o->cb) {
        cmd_trigger_oom = 0;
        o->cb(c, NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY, 512, o->cb_data);
    }
    o->recording = 0;
    if (cmd_use_host_seg) return (NVNcommandHandle)(uintptr_t)host_seg_buf;
    o->used += 16;
    return (NVNcommandHandle)(uintptr_t)o->cur;
}
static void c_call(NVNcommandBuffer *c, int n, const NVNcommandHandle *h) {
    assert(c == live_cmd && n == expected_handle_n);
    for (int i = 0; i < n; ++i) assert(h[i] == expected_handles[i]);
    ++cmd_calls;
}
static void c_copy(NVNcommandBuffer *c, int n, const NVNcommandHandle *h) {
    assert(c == live_cmd && n == expected_handle_n);
    for (int i = 0; i < n; ++i) assert(h[i] == expected_handles[i]);
    ++cmd_copies;
}
static void q_submit(NVNqueue *q, int n, const NVNcommandHandle *h) {
    assert(q == live_queue && n == expected_handle_n);
    assert(gfx_trywrlock(active->host) == 0);
    gfx_wrunlock(active->host);
    assert(pthread_mutex_trylock(&active->host->lock) == 0);
    pthread_mutex_unlock(&active->host->lock);
    for (int i = 0; i < n; ++i) assert(h[i] == expected_handles[i]);
    ++cmd_submits;
}
static void *resolve_test(const char *name);
static void mock_guest_cb(uint32_t pc, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) {
    assert(pc == 0x00401000u && r1 == NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY &&
           r2 == 512 && r3 == 0x12345678u);
    ++cmd_oom_cbs;
    // Re-entrantly add command memory from the callback (same as real guest OOM handler).
    NxArm32 *h = active->host;
    assert(gfx_lock_mode == 1);
    gfx_rdunlock(h, active);
    uint32_t regs[4] = {r0, POOL, 8192, 4096};
    strcpy((char *)h->window + HEAP, "nvnCommandBufferAddCommandMemory");
    uint32_t boot[4] = {HEAP, 0, 0, 0};
    gfx_wrlock(h);
    assert(a32_boot_nvn(&h->bindings, (void *)resolve_test, boot) == 1);
    assert(a32_call_forced(&h->bindings, (boot[0] - ARM32_HLE_BASE) / 4, regs) == 1);
    gfx_wrunlock(h);
    gfx_rdlock(h, active);
}
static void *resolve_test(const char *name) {
    if (!strcmp(name, "nvnCommandBufferInitialize")) return (void *)c_init;
    if (!strcmp(name, "nvnCommandBufferFinalize")) return (void *)c_fini;
    if (!strcmp(name, "nvnCommandBufferSetDebugLabel")) return (void *)c_label;
    if (!strcmp(name, "nvnCommandBufferSetMemoryCallback")) return (void *)c_set_cb;
    if (!strcmp(name, "nvnCommandBufferSetMemoryCallbackData")) return (void *)c_set_cbdata;
    if (!strcmp(name, "nvnCommandBufferAddCommandMemory")) return (void *)c_add_cmd;
    if (!strcmp(name, "nvnCommandBufferAddControlMemory")) return (void *)c_add_ctl;
    if (!strcmp(name, "nvnCommandBufferGetCommandMemorySize")) return (void *)c_cmd_size;
    if (!strcmp(name, "nvnCommandBufferDrawArrays")) return (void *)c_draw;
    if (!strcmp(name, "nvnCommandBufferSetRenderEnable")) return (void *)c_enable;
    if (!strcmp(name, "nvnCommandBufferSetRenderEnableConditional")) return (void *)c_condition;
    if (!strcmp(name, "nvnCommandBufferGetCommandMemoryUsed")) return (void *)c_cmd_used;
    if (!strcmp(name, "nvnCommandBufferGetCommandMemoryFree")) return (void *)c_cmd_free;
    if (!strcmp(name, "nvnCommandBufferGetControlMemorySize")) return (void *)c_ctl_size;
    if (!strcmp(name, "nvnCommandBufferGetControlMemoryUsed")) return (void *)c_ctl_used;
    if (!strcmp(name, "nvnCommandBufferGetControlMemoryFree")) return (void *)c_ctl_size;
    if (!strcmp(name, "nvnCommandBufferBeginRecording")) return (void *)c_begin;
    if (!strcmp(name, "nvnCommandBufferEndRecording")) return (void *)c_end;
    if (!strcmp(name, "nvnCommandBufferIsRecording")) return (void *)c_is_rec;
    if (!strcmp(name, "nvnCommandBufferCallCommands")) return (void *)c_call;
    if (!strcmp(name, "nvnCommandBufferCopyCommands")) return (void *)c_copy;
    if (!strcmp(name, "nvnQueueSubmitCommands")) return (void *)q_submit;
    if (!strcmp(name, "nvnSyncInitialize")) return (void *)s_init;
    if (!strcmp(name, "nvnSyncFinalize")) return (void *)s_fini;
    if (!strcmp(name, "nvnSyncSetDebugLabel")) return (void *)s_label;
    if (!strcmp(name, "nvnSyncWait")) return (void *)s_wait;
    if (!strcmp(name, "nvnQueueFenceSync")) return (void *)q_fence_sync;
    if (!strcmp(name, "nvnQueueWaitSync")) return (void *)q_wait_sync;
    if (!strcmp(name, "nvnWindowAcquireTexture")) return (void *)w_acq;
    if (!strcmp(name, "nvnQueueAcquireTexture")) return (void *)q_acq;
    if (!strcmp(name, "nvnQueuePresentTexture")) return (void *)q_present;
    if (!strcmp(name, "nvnBufferBuilderSetDefaults")) return (void *)bb_defaults;
    if (!strcmp(name, "nvnBufferBuilderSetDevice")) return (void *)bb_device;
    if (!strcmp(name, "nvnBufferBuilderSetStorage")) return (void *)bb_storage;
    if (!strcmp(name, "nvnBufferInitialize")) return (void *)b_init;
    if (!strcmp(name, "nvnBufferFinalize")) return (void *)b_fini;
    if (!strcmp(name, "nvnBufferSetDebugLabel")) return (void *)b_label;
    if (!strcmp(name, "nvnBufferMap")) return (void *)b_map;
    if (!strcmp(name, "nvnBufferGetAddress")) return (void *)b_addr;
    if (!strcmp(name, "nvnBufferFlushMappedRange")) return (void *)b_flush;
    if (!strcmp(name, "nvnBufferInvalidateMappedRange")) return (void *)b_flush;
    if (!strcmp(name, "nvnBufferGetDebugID")) return (void *)b_dbg_id;
    if (!strcmp(name, "nvnEventBuilderSetDefaults")) return (void *)eb_defaults;
    if (!strcmp(name, "nvnEventBuilderSetStorage")) return (void *)eb_storage;
    if (!strcmp(name, "nvnEventInitialize")) return (void *)e_init;
    if (!strcmp(name, "nvnEventFinalize")) return (void *)e_fini;
    if (!strcmp(name, "nvnEventGetValue")) return (void *)e_val;
    if (!strcmp(name, "nvnEventSignal")) return (void *)e_sig;
    if (!strcmp(name, "nvnTextureBuilderSetDefaults")) return (void *)tb_defaults;
    if (!strcmp(name, "nvnTextureBuilderSetFlags")) return (void *)tb_flags;
    if (!strcmp(name, "nvnTextureBuilderSetSize2D")) return (void *)tb_size2d;
    if (!strcmp(name, "nvnTextureBuilderSetFormat")) return (void *)tb_format;
    if (!strcmp(name, "nvnTextureBuilderSetSwizzle")) return (void *)tb_swizzle;
    if (!strcmp(name, "nvnTextureBuilderGetStorageSize")) return (void *)tb_size;
    if (!strcmp(name, "nvnTextureBuilderGetStorageAlignment")) return (void *)tb_align;
    if (!strcmp(name, "nvnTextureInitialize")) return (void *)t_init;
    if (!strcmp(name, "nvnTextureFinalize")) return (void *)t_fini;
    if (!strcmp(name, "nvnTextureGetFlags")) return (void *)abort;
    if (!strcmp(name, "nvnTextureGetWidth")) return (void *)t_width;
    if (!strcmp(name, "nvnTextureGetHeight")) return (void *)t_height;
    if (!strcmp(name, "nvnTextureGetTextureAddress")) return (void *)t_addr;
    if (!strcmp(name, "nvnTextureGetSwizzle")) return (void *)t_get_swz;
    if (!strcmp(name, "nvnTextureViewSetDefaults")) return (void *)tv_defaults;
    if (!strcmp(name, "nvnTextureViewSetSwizzle")) return (void *)tv_swizzle;
    if (!strcmp(name, "nvnTexturePoolRegisterTexture")) return (void *)tp_reg;
    if (!strcmp(name, "nvnWindowBuilderSetDefaults")) return (void *)wb_defaults;
    if (!strcmp(name, "nvnWindowBuilderSetDevice")) return (void *)wb_device;
    if (!strcmp(name, "nvnWindowBuilderSetNativeWindow")) return (void *)wb_native;
    if (!strcmp(name, "nvnWindowBuilderSetTextures")) return (void *)wb_textures;
    if (!strcmp(name, "nvnWindowBuilderSetPresentInterval")) return (void *)wb_interval;
    if (!strcmp(name, "nvnWindowInitialize")) return (void *)w_init;
    if (!strcmp(name, "nvnWindowFinalize")) return (void *)w_fini;
    if (!strcmp(name, "nvnWindowSetCrop")) return (void *)w_set_crop;
    if (!strcmp(name, "nvnWindowGetCrop")) return (void *)w_get_crop;
    if (!strcmp(name, "nvnWindowGetPresentInterval")) return (void *)w_get_itv;
    if (!strcmp(name, "nvnDeviceBuilderSetDefaults")) return (void *)dev_defaults;
    if (!strcmp(name, "nvnDeviceInitialize")) return (void *)dev_init;
    if (!strcmp(name, "nvnDeviceFinalize")) return (void *)dev_fini;
    if (!strcmp(name, "nvnQueueBuilderSetDefaults")) return (void *)qb_defaults;
    if (!strcmp(name, "nvnQueueBuilderSetDevice")) return (void *)qb_device;
    if (!strcmp(name, "nvnQueueBuilderSetFlags")) return (void *)qb_flags;
    if (!strcmp(name, "nvnQueueBuilderSetCommandMemorySize")) return (void *)qb_cmd;
    if (!strcmp(name, "nvnQueueBuilderSetComputeMemorySize")) return (void *)qb_comp;
    if (!strcmp(name, "nvnQueueBuilderSetControlMemorySize")) return (void *)qb_ctl;
    if (!strcmp(name, "nvnQueueBuilderSetCommandFlushThreshold")) return (void *)qb_flush;
    if (!strcmp(name, "nvnQueueBuilderSetQueueMemory")) return (void *)qb_mem;
    if (!strcmp(name, "nvnQueueBuilderGetQueueMemorySize")) return (void *)qb_get_size;
    if (!strcmp(name, "nvnQueueInitialize")) return (void *)q_init;
    if (!strcmp(name, "nvnQueueFinalize")) return (void *)q_fini;
    if (!strcmp(name, "nvnQueueFlush")) return (void *)q_flush;
    if (!strcmp(name, "nvnQueueFinish")) return (void *)q_finish;
    if (!strcmp(name, "nvnQueueResetMemoryUsageCounts")) return (void *)q_reset;
    if (!strcmp(name, "nvnQueueSetDebugLabel")) return (void *)q_label;
    if (!strcmp(name, "nvnQueueGetError")) return (void *)q_err;
    if (!strcmp(name, "nvnSamplerBuilderSetDefaults")) return (void *)sampler_defaults;
    if (!strcmp(name, "nvnSamplerBuilderSetDevice")) return (void *)sampler_device;
    if (!strcmp(name, "nvnSamplerBuilderSetLodClamp")) return (void *)sampler_clamp;
    if (!strcmp(name, "nvnSamplerBuilderSetBorderColor")) return (void *)sampler_border;
    if (!strcmp(name, "nvnSamplerInitialize")) return (void *)make_sampler;
    if (!strcmp(name, "nvnSamplerFinalize")) return (void *)drop_sampler;
    if (!strcmp(name, "nvnSamplerPoolRegisterSampler")) return (void *)reg_object;
    if (!strcmp(name, "nvnSamplerPoolRegisterSamplerBuilder")) return (void *)reg_builder;
    if (!strcmp(name, "nvnDeviceGetInteger")) return (void *)device_query;
    if (!strcmp(name, "nvnSamplerPoolInitialize")) return (void *)init_sampler;
    if (!strcmp(name, "nvnTexturePoolInitialize")) return (void *)init_texture;
    if (!strcmp(name, "nvnSamplerPoolFinalize")) return (void *)end_sampler;
    if (!strcmp(name, "nvnTexturePoolFinalize")) return (void *)end_texture;
#define METHOD(key, fn) if (!strcmp(name, "nvnMemoryPool" #key)) return (void *)fn
    METHOD(BuilderSetDefaults, defaults);
    METHOD(BuilderSetDevice, device);
    METHOD(BuilderSetStorage, storage);
    METHOD(BuilderSetFlags, flags);
    METHOD(Initialize, initialize);
    METHOD(Finalize, finish);
    METHOD(Map, mapped);
    METHOD(MapVirtual, map_virtual);
    METHOD(GetBufferAddress, address);
    METHOD(GetSize, size_of_pool);
    METHOD(GetFlags, get_flags);
    METHOD(FlushMappedRange, flush);
    METHOD(InvalidateMappedRange, flush);
#undef METHOD
    return (void *)abort; // Guest-only builder getters must never call a host getter.
}
static uint32_t invoke5(const char *name, uint32_t a, uint32_t b, uint32_t c, uint32_t d,
                        uint32_t s0, int expected) {
    NxArm32 *h = active->host;
    strcpy((char *)h->window + HEAP, name);
    uint32_t regs[16] = {HEAP, 0, 0, 0};
    assert(a32_boot_nvn(&h->bindings, (void *)resolve_test, regs) == 1 && regs[0]);
    uint32_t slot = (regs[0] - ARM32_HLE_BASE)/4;
    enum { STACK_SLOT = HEAP + 128 * 1024 - 64 };
    memcpy(h->window + STACK_SLOT, &s0, 4);
    regs[0] = a; regs[1] = b; regs[2] = c; regs[3] = d; regs[13] = STACK_SLOT;
    assert(a32_call_forced(&h->bindings, slot, regs) == expected);
    if (!strcmp(name, "nvnMemoryPoolGetBufferAddress") || !strcmp(name, "nvnTextureGetTextureAddress") ||
        !strcmp(name, "nvnBufferGetAddress"))
        assert(!regs[1]);
    return regs[0];
}
static uint32_t invoke4(const char *name, uint32_t a, uint32_t b, uint32_t c, uint32_t d, int expected) {
    return invoke5(name, a, b, c, d, 0, expected);
}
static uint32_t invoke(const char *name, uint32_t a, uint32_t b, uint32_t c, int expected) {
    return invoke4(name, a, b, c, 0, expected);
}
#define CALL(name, a, b, c) invoke("nvnMemoryPool" #name, a, b, c, 1)
#define BAD(name, a, b, c) invoke("nvnMemoryPool" #name, a, b, c, -1)
static void test_virtual_maps(NxArm32 *h) {
    enum { VP = HEAP + 2048, REQS = HEAP + 4096 };
    virtual_builder = 1;
    CALL(BuilderSetDevice, BUILDER, DEVICE, 0);
    CALL(BuilderSetStorage, BUILDER, 0, SIZE);
    CALL(BuilderSetFlags, BUILDER, NVN_MEMORY_POOL_FLAGS_VIRTUAL, 0);
    assert(CALL(Initialize, VP, BUILDER, 0));
    virtual_builder = 0;
    uint64_t requests[10] = {POOL, 0, 0, SIZE, 0, POOL, 0, 0, SIZE, 0};
    const uint64_t bad[][3] = {
        {1,0,4096}, {0,1,4096}, {0,0,4095}, {4096,0,SIZE}, {0,4096,SIZE},
        {UINT64_MAX-4095,0,4096}, {0,0,UINT64_MAX-4095}
    };
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        memcpy(requests + 6, bad[i], sizeof bad[i]);
        memcpy(h->window + REQS, requests, sizeof requests);
        assert(!CALL(MapVirtual, VP, 2, REQS));
    }
    assert(!map_calls && !((pool_t *)virtual_live)->vmode);
    assert(CALL(MapVirtual, VP, 1, REQS) && map_calls == 1);
    memcpy(requests + 5, requests, 40);
    memcpy(h->window + REQS, requests, sizeof requests);
    assert(CALL(MapVirtual, VP, 2, REQS) && map_calls == 2);
    CALL(Finalize, VP, 0, 0);
    assert(!virtual_live);
}
static void test_samplers(NxArm32 *h) {
    enum { S = HEAP+2048, B = HEAP+4096, C = B+128, OBJ = B+256,
           COLOR = B+512, END = HEAP+(2u<<20) };
#define SAMPLE(name, a, b, c, rc) invoke("nvnSampler" #name, a, b, c, rc)
    assert(CALL(Initialize, POOL, BUILDER, 0));
    assert(invoke4("nvnSamplerPoolInitialize", S, POOL, 0, 512, 1));
    h->bindings.sdk_major = 8;
    SAMPLE(BuilderSetDevice, B, DEVICE, 0, 1);
    SAMPLE(BuilderSetDefaults, B, 0, 0, 1);
    assert(rd(h->window+B) == DEVICE && !rd(h->window+B+4));
    SAMPLE(BuilderSetDevice, B, END, 0, -1);
    SAMPLE(BuilderSetBorderColor, B, END-12, 0, -1);
    memcpy(h->window+COLOR, (float[]){0, 0.25f, 0.5f, 0.75f}, 16);
    SAMPLE(BuilderSetBorderColor, B, COLOR, 0, 1);
    SAMPLE(BuilderSetLodClamp, B, 0, 0, -1); // no VFP context
    // Use the actual runtime dispatch with unrelated values in r1:r2.
    strcpy((char *)h->window+HEAP, "nvnSamplerBuilderSetLodClamp");
    arm32_ctx_t *c = &active->cpu;
    c->r[0] = HEAP;
    assert(a32_boot_nvn(&h->bindings, (void *)resolve_test, c->r) == 1);
    uint32_t slot = (c->r[0] - ARM32_HLE_BASE) / 4;
    c->r[0] = B; c->r[1] = 1; c->r[2] = 2;
    memcpy(c->v, (float[]){-1.25f, 3.5f}, 8);
    arm32_hle_dispatch(slot, c);
    assert(c->r[0] == B && c->r[1] == 1 && c->r[2] == 2);
    memcpy(h->window+C, h->window+B, sizeof(NVNsamplerBuilder));
    SAMPLE(BuilderSetDefaults, B, 0, 0, 1);
    SAMPLE(Initialize, END-48, C, 0, -1);
    memset(h->window+OBJ, 0xaa, 100);
    assert(SAMPLE(Initialize, OBJ, C, 0, 1));
    assert(!rd(h->window+OBJ+92) && rd(h->window+OBJ+96) == 0xaaaaaaaa);
    SAMPLE(PoolRegisterSampler, S, 512, OBJ, -1);
    SAMPLE(PoolRegisterSampler, POOL, 511, OBJ, -1);
    SAMPLE(PoolRegisterSampler, S, 511, OBJ, 1);
    SAMPLE(PoolRegisterSamplerBuilder, S, 256, C, 1);
    SAMPLE(Finalize, OBJ, 0, 0, 1);
    SAMPLE(PoolRegisterSampler, S, 511, OBJ, -1);
    h->bindings.sdk_major = 16;
    assert(SAMPLE(Initialize, END-48, C, 0, 1));
    SAMPLE(Finalize, END-48, 0, 0, 1);
    SAMPLE(PoolFinalize, S, 0, 0, 1);
    SAMPLE(PoolRegisterSamplerBuilder, S, 256, C, -1);
    assert(registrations == 2);
    // Cross-thread stack visibility: a worker can synchronize on main_thread's stack.
    h->main_thread.stack_top = ARM32_STACK_START + BLOCK + STACK;
    h->main_thread.stack_bytes = STACK;
    h->workers[0].state = STARTED;
    h->workers[0].thread.host = h;
    h->workers[0].thread.stack_top = ARM32_STACK_START + 3 * BLOCK + 2 * STACK;
    h->workers[0].thread.stack_bytes = STACK;
    h->workers[0].thread.tls = ARM32_TLS_START + BLOCK;
    active = &h->workers[0].thread;
    assert(guest_bytes(h, h->main_thread.stack_top - 64, 4, 1));
    assert(!guest_bytes(h, ARM32_TLS_START, 4, 1)); // other thread's TLS stays private
    active = &h->main_thread;
    h->workers[0] = (Worker){0};
    h->main_thread.stack_top = 0;
    h->main_thread.stack_bytes = 0;
    active = NULL;
    nxhost_arm32_close(h);
#undef SAMPLE
    puts("PASS VFP arguments, builder copies, SDK 8/16 extents, registration and lifetime bounds");
}

static void test_descriptors(NxArm32 *h) {
    enum { S = HEAP + 2048, T = HEAP + 2112 };
#define DESC(name, addr, parent, off, n, rc) invoke4("nvn" #name, addr, parent, off, n, rc)
    assert(CALL(Initialize, POOL, BUILDER, 0));
    DESC(SamplerPoolInitialize, S, POOL+4, 0, 512, -1);
    DESC(SamplerPoolInitialize, S, POOL, 0, 513, -1);
    DESC(SamplerPoolInitialize, S, POOL, 0, 0, -1);
    DESC(SamplerPoolInitialize, S, POOL, 0, UINT32_MAX, -1);
    DESC(TexturePoolInitialize, T, POOL, UINT32_MAX, 1, -1);
    DESC(TexturePoolInitialize, T, POOL, 16384, 257, -1);
    DESC(TexturePoolInitialize, POOL, POOL, 16384, 256, -1);
    fail_descriptor = 1;
    assert(!DESC(SamplerPoolInitialize, S, POOL, 0, 512, 1));
    assert(!h->bindings.descriptor_count);
    fail_descriptor = 0;
    assert(DESC(SamplerPoolInitialize, S, POOL, 0, 512, 1));
    DESC(TexturePoolInitialize, S+4, POOL, 16384, 256, -1);
    assert(DESC(TexturePoolInitialize, T, POOL, 16384, 256, 1));
    assert(!rd(h->window+S) && !rd(h->window+T) && h->bindings.descriptor_count == 2);
    assert(DESC(SamplerPoolGetMemoryPool, S, 0, 0, 0, 1) == POOL);
    assert(DESC(SamplerPoolGetSize, S, 0, 0, 0, 1) == 512);
    assert(DESC(TexturePoolGetMemoryOffset, T, 0, 0, 0, 1) == 16384);
    assert(DESC(TexturePoolGetSize, T, 0, 0, 0, 1) == 256);
    DESC(SamplerPoolFinalize, T, 0, 0, 0, -1);
    BAD(Finalize, POOL, 0, 0);
    DESC(SamplerPoolFinalize, S, 0, 0, 0, 1);
    DESC(SamplerPoolGetSize, S, 0, 0, 0, -1);
    BAD(Finalize, POOL, 0, 0);
    DESC(TexturePoolFinalize, T, 0, 0, 0, 1);
    CALL(Finalize, POOL, 0, 0);
    assert(!sampler && !texture && !live);
    assert(CALL(Initialize, POOL, BUILDER, 0));
    assert(DESC(TexturePoolInitialize, T, POOL, 16384, 256, 1));
    assert(DESC(SamplerPoolInitialize, S, POOL, 0, 512, 1));
    // Cross-thread stack visibility: a worker can synchronize on main_thread's stack.
    h->main_thread.stack_top = ARM32_STACK_START + BLOCK + STACK;
    h->main_thread.stack_bytes = STACK;
    h->workers[0].state = STARTED;
    h->workers[0].thread.host = h;
    h->workers[0].thread.stack_top = ARM32_STACK_START + 3 * BLOCK + 2 * STACK;
    h->workers[0].thread.stack_bytes = STACK;
    h->workers[0].thread.tls = ARM32_TLS_START + BLOCK;
    active = &h->workers[0].thread;
    assert(guest_bytes(h, h->main_thread.stack_top - 64, 4, 1));
    assert(!guest_bytes(h, ARM32_TLS_START, 4, 1)); // other thread's TLS stays private
    active = &h->main_thread;
    h->workers[0] = (Worker){0};
    h->main_thread.stack_top = 0;
    h->main_thread.stack_bytes = 0;
    active = NULL;
    nxhost_arm32_close(h);
    assert(!sampler && !texture && !live && finalized == 2);
#undef DESC
    puts("PASS descriptor bounds, widths, failed init, getters, parent retention, reuse and ordered shutdown");
}

static void test_queues(NxArm32 *h) {
    enum { QB = HEAP + 131072, QCOPY = QB + 128, QOBJ = HEAP + 196608,
           QMEM = HEAP + 262144, ERRINFO = QB + 256 };
#define Q(name, a, b, c, rc) invoke("nvnQueue" #name, a, b, c, rc)
    // Reject uninitialized device; accept 4-byte-aligned live device and preserve across SetDefaults.
    Q(BuilderSetDevice, QB, DEVICE + 4, 0, -1);
    Q(BuilderSetDevice, QB, DEVICE, 0, 1);
    Q(BuilderSetDefaults, QB, 0, 0, 1);
    assert(Q(BuilderGetDevice, QB, 0, 0, 1) == DEVICE);
    assert(Q(BuilderGetCommandMemorySize, QB, 0, 0, 1) == 65536);
    assert(Q(BuilderGetComputeMemorySize, QB, 0, 0, 1) == 262144);
    assert(Q(BuilderGetControlMemorySize, QB, 0, 0, 1) == 16384);
    assert(Q(BuilderGetCommandFlushThreshold, QB, 0, 0, 1) == 4096);
    assert(Q(BuilderGetQueuePriority, QB, 0, 0, 1) == 200);
    Q(BuilderSetFlags, QB, 3, 0, 1);
    Q(BuilderSetCommandMemorySize, QB, 131072, 0, 1);
    Q(BuilderSetComputeMemorySize, QB, 65536, 0, 1);
    Q(BuilderSetControlMemorySize, QB, 32768, 0, 1);
    Q(BuilderSetCommandFlushThreshold, QB, 8192, 0, 1);
    Q(BuilderSetQueuePriority, QB, 300, 0, 1);
    uint32_t need = Q(BuilderGetQueueMemorySize, QB, 0, 0, 1);
    assert(need == 131072 + 65536 + 32768);
    // Reject 32-bit overflow in GetQueueMemorySize.
    Q(BuilderSetCommandMemorySize, QB, UINT32_MAX, 0, 1);
    Q(BuilderGetQueueMemorySize, QB, 0, 0, -1);
    Q(BuilderSetCommandMemorySize, QB, 131072, 0, 1);
    // Copy builder and reset original; copy must preserve values.
    Q(BuilderSetQueueMemory, QB, QMEM, need, 1);
    memcpy(h->window + QCOPY, h->window + QB, sizeof(NVNqueueBuilder));
    Q(BuilderSetDefaults, QB, 0, 0, 1);
    assert(Q(BuilderGetMemory, QB, 0, 0, 1) == 0);
    assert(Q(BuilderGetDevice, QCOPY, 0, 0, 1) == DEVICE);
    assert(Q(BuilderGetFlags, QCOPY, 0, 0, 1) == 3);
    assert(Q(BuilderGetMemory, QCOPY, 0, 0, 1) == QMEM);
    assert(Q(BuilderGetMemorySize, QCOPY, 0, 0, 1) == need);
    assert(Q(BuilderGetQueuePriority, QCOPY, 0, 0, 1) == 300);
    // Reject undersized queue memory and overlapping device/queue object addresses.
    Q(BuilderSetQueueMemory, QB, QMEM, need - 4096, 1);
    Q(Initialize, QOBJ, QB, 0, -1);
    Q(Initialize, DEVICE, QCOPY, 0, -1);
    // Failed init must not leak or register a queue.
    fail_queue = 1;
    assert(!Q(Initialize, QOBJ, QCOPY, 0, 1) && !h->bindings.queue_count && !live_queue);
    fail_queue = 0;
    assert(Q(Initialize, QOBJ, QCOPY, 0, 1) && h->bindings.queue_count == 1 && live_queue);
    // Reject duplicate init and finalizing parent device while queue is live.
    Q(Initialize, QOBJ, QCOPY, 0, -1);
    invoke("nvnDeviceFinalize", DEVICE, 0, 0, -1);
    Q(SetDebugLabel, QOBJ, HEAP, 0, 1);
    Q(Flush, QOBJ, 0, 0, 1);
    Q(ResetMemoryUsageCounts, QOBJ, 0, 0, 1);
    assert(Q(GetError, QOBJ, 0, 0, 1) == 0);
    assert(Q(GetError, QOBJ, ERRINFO, 0, 1) == 0);
    // Exercise nvnQueueFinish through arm32_hle_dispatch to verify unlocked blocking execution.
    strcpy((char *)h->window + HEAP, "nvnQueueFinish");
    arm32_ctx_t *c = &active->cpu;
    c->r[0] = HEAP;
    assert(a32_boot_nvn(&h->bindings, (void *)resolve_test, c->r) == 1);
    uint32_t slot = (c->r[0] - ARM32_HLE_BASE) / 4;
    c->r[0] = QOBJ;
    arm32_hle_dispatch(slot, c);
    assert(queue_flushes == 1 && queue_resets == 1 && queue_finishes == 1);
    // Finalize queue, then initialize without explicit queue memory (NULL, 0) and rely on ordered shutdown.
    Q(Finalize, QOBJ, 0, 0, 1);
    assert(!live_queue && !h->bindings.queue_count);
    Q(BuilderSetDefaults, QB, 0, 0, 1);
    assert(Q(Initialize, QOBJ, QB, 0, 1) && live_queue);
    active = NULL;
    nxhost_arm32_close(h);
    assert(!live_queue && !live_dev && queue_finalized == 2);
#undef Q
    puts("PASS shadowed 4B-aligned device, queue builder copies, size/memory validation, unlocked Finish and ordered shutdown");
}

static void test_textures(NxArm32 *h) {
    enum { TP = HEAP + 2112, TB = HEAP + 131072, TBCOPY = TB + 256, T0 = TB + 512,
           T1 = TB + 1024, TV = TB + 1536, WB = TB + 2048, TARR = TB + 2304,
           WIN = TB + 2560, OUT = TB + 3584 };
    h->bindings.sdk_major = 8;
    h->bindings.native_window = &win_dummy;
    assert(CALL(Initialize, POOL, BUILDER, 0));
    assert(invoke4("nvnTexturePoolInitialize", TP, POOL, 16384, 256, 1));
    // Texture builder: device preservation across SetDefaults, 5-arg Swizzle on stack, copy survival.
    invoke("nvnTextureBuilderSetDevice", TB, DEVICE + 4, 0, -1);
    invoke("nvnTextureBuilderSetDevice", TB, DEVICE, 0, 1);
    invoke("nvnTextureBuilderSetDefaults", TB, 0, 0, 1);
    assert(invoke("nvnTextureBuilderGetDevice", TB, 0, 0, 1) == DEVICE);
    invoke("nvnTextureBuilderSetFlags", TB, 1, 0, 1);
    invoke("nvnTextureBuilderSetSize2D", TB, 32, 32, 1);
    invoke("nvnTextureBuilderSetFormat", TB, 0x25, 0, 1);
    invoke5("nvnTextureBuilderSetSwizzle", TB, 2, 3, 4, 5, 1);
    assert(invoke("nvnTextureBuilderGetStorageSize", TB, 0, 0, 1) == 4096);
    assert(invoke("nvnTextureBuilderGetStorageAlignment", TB, 0, 0, 1) == 512);
    // Reject pool storage overflow, then set valid offsets for two textures.
    invoke("nvnTextureBuilderSetStorage", TB, POOL, SIZE - 2048, 1);
    invoke("nvnTextureInitialize", T0, TB, 0, -1);
    invoke("nvnTextureBuilderSetStorage", TB, POOL, 0, 1);
    memcpy(h->window + TBCOPY, h->window + TB, sizeof(NVNtextureBuilder));
    invoke("nvnTextureBuilderSetDefaults", TB, 0, 0, 1);
    assert(invoke("nvnTextureInitialize", T0, TBCOPY, 0, 1) == 1);
    invoke("nvnTextureBuilderSetStorage", TBCOPY, POOL, 4096, 1);
    assert(invoke("nvnTextureInitialize", T1, TBCOPY, 0, 1) == 1);
    assert(invoke("nvnTextureGetWidth", T0, 0, 0, 1) == 32);
    assert(invoke("nvnTextureGetHeight", T0, 0, 0, 1) == 32);
    assert(invoke("nvnTextureGetMemoryPool", T1, 0, 0, 1) == POOL);
    assert(invoke("nvnTextureGetMemoryOffset", T1, 0, 0, 1) == 4096);
    assert(invoke("nvnTextureGetTextureAddress", T1, 0, 0, 1) == STORAGE + 4096);
    invoke5("nvnTextureGetSwizzle", T0, OUT, OUT + 4, OUT + 8, OUT + 12, 1);
    assert(rd(h->window + OUT) == 2 && rd(h->window + OUT + 12) == 5);
    // TextureView (5-arg Swizzle on stack) + TexturePoolRegisterTexture.
    invoke("nvnTextureViewSetDefaults", TV, 0, 0, 1);
    invoke5("nvnTextureViewSetSwizzle", TV, 2, 3, 4, 5, 1);
    invoke4("nvnTexturePoolRegisterTexture", TP, 255, T0, TV, 1);
    assert(tex_regs == 1);
    invoke4("nvnTexturePoolRegisterTexture", TP, 254, T0 + 4, 0, -1);
    invoke4("nvnTexturePoolRegisterTexture", TP, 254, 0, 0, 1);
    assert(tex_regs == 2);
    assert(!invoke("nvnTextureGetFlags", 0, 0, 0, 1));
    invoke("nvnTextureGetFlags", T0 + 4, 0, 0, -1);
    // Window builder & WindowInitialize: native token translation, texture array marshaling, 5-arg SetCrop.
    invoke("nvnWindowBuilderSetDevice", WB, DEVICE, 0, 1);
    invoke("nvnWindowBuilderSetDefaults", WB, 0, 0, 1);
    assert(invoke("nvnWindowBuilderGetDevice", WB, 0, 0, 1) == DEVICE);
    assert(invoke("nvnWindowBuilderGetPresentInterval", WB, 0, 0, 1) == 1);
    invoke("nvnWindowBuilderSetNativeWindow", WB, 0xdeadbeefu, 0, -1);
    invoke("nvnWindowBuilderSetNativeWindow", WB, A32_VI_WINDOW_TOKEN, 0, 1);
    invoke("nvnWindowBuilderSetPresentInterval", WB, 2, 0, 1);
    uint32_t arr[2] = {T0, T1};
    memcpy(h->window + TARR, arr, sizeof arr);
    invoke("nvnWindowBuilderSetTextures", WB, 2, TARR, 1);
    assert(invoke("nvnWindowBuilderGetNumTextures", WB, 0, 0, 1) == 2);
    assert(invoke("nvnWindowBuilderGetTexture", WB, 1, 0, 1) == T1);
    assert(invoke("nvnWindowInitialize", WIN, WB, 0, 1) == 1 && live_win);
    assert(invoke("nvnWindowGetNativeWindow", WIN, 0, 0, 1) == A32_VI_WINDOW_TOKEN);
    assert(invoke("nvnWindowGetPresentInterval", WIN, 0, 0, 1) == 2);
    assert(invoke("nvnWindowGetNumTextures", WIN, 0, 0, 1) == 2);
    invoke5("nvnWindowSetCrop", WIN, 10, 20, 1280, 720, 1);
    invoke("nvnWindowGetCrop", WIN, OUT, 0, 1);
    assert(rd(h->window + OUT) == 10 && rd(h->window + OUT + 4) == 20 &&
           rd(h->window + OUT + 8) == 1280 && rd(h->window + OUT + 12) == 720);
    // Cannot finalize a texture or device while a window references them.
    invoke("nvnTextureFinalize", T0, 0, 0, -1);
    invoke("nvnDeviceFinalize", DEVICE, 0, 0, -1);
    // A command buffer reuses a stack temporary after the texture moved to the heap.
    enum { TEMP = ARM32_STACK_START + BLOCK, COPY = WIN + 1024 };
    h->main_thread.stack_top = TEMP + STACK;
    h->main_thread.stack_bytes = STACK;
    assert(!mprotect(h->window + TEMP, STACK, PROT_READ | PROT_WRITE));
    invoke("nvnTextureBuilderSetStorage", TBCOPY, POOL, 8192, 1);
    assert(invoke("nvnTextureInitialize", TEMP, TBCOPY, 0, 1));
    memcpy(h->window + COPY, h->window + TEMP, 0xC0);
    assert(invoke("nvnCommandBufferInitialize", TEMP, DEVICE, 0, 1));
    assert(invoke("nvnTextureGetMemoryOffset", COPY, 0, 0, 1) == 8192);
    invoke("nvnCommandBufferFinalize", TEMP, 0, 0, 1);
    invoke("nvnTextureFinalize", COPY, 0, 0, 1);
    // Value-copying a heap texture before re-initializing the source slot must keep the copy valid.
    enum { TSRC = WIN + 512, TCOP = WIN + 1024 };
    invoke("nvnTextureBuilderSetStorage", TBCOPY, POOL, 8192, 1);
    assert(invoke("nvnTextureInitialize", TSRC, TBCOPY, 0, 1) == 1);
    memcpy(h->window + TCOP, h->window + TSRC, 0xC0);
    invoke("nvnTextureBuilderSetStorage", TBCOPY, POOL, 12288, 1);
    assert(invoke("nvnTextureInitialize", TSRC, TBCOPY, 0, 1) == 1);
    assert(invoke("nvnTextureGetMemoryOffset", TCOP, 0, 0, 1) == 8192);
    assert(invoke("nvnTextureGetMemoryOffset", TSRC, 0, 0, 1) == 12288);
    invoke("nvnTextureFinalize", TSRC, 0, 0, 1);
    assert(invoke("nvnTextureGetMemoryOffset", TCOP, 0, 0, 1) == 8192);
    invoke("nvnTextureFinalize", TCOP, 0, 0, 1);
    invoke("nvnTextureFinalize", TCOP, 0, 0, -1);
    // Finalizing a copy while the owner still holds the token must leave the owner live (vka_texown).
    unsigned finis_before = tex_finis;
    invoke("nvnTextureBuilderSetStorage", TBCOPY, POOL, 8192, 1);
    assert(invoke("nvnTextureInitialize", TSRC, TBCOPY, 0, 1) == 1);
    memcpy(h->window + TCOP, h->window + TSRC, 0xC0);
    invoke("nvnTextureFinalize", TCOP, 0, 0, 1);
    assert(tex_finis == finis_before);
    invoke("nvnTextureFinalize", TCOP, 0, 0, -1);
    assert(invoke("nvnTextureGetMemoryOffset", TSRC, 0, 0, 1) == 8192);
    invoke("nvnTextureFinalize", TSRC, 0, 0, 1);
    assert(tex_finis == finis_before + 1);
    // Finalizing the owner while a copy survives on a live pool must re-materialize the copy on use.
    invoke("nvnTextureBuilderSetStorage", TBCOPY, POOL, 12288, 1);
    assert(invoke("nvnTextureInitialize", TSRC, TBCOPY, 0, 1) == 1);
    memcpy(h->window + TCOP, h->window + TSRC, 0xC0);
    invoke("nvnTextureFinalize", TSRC, 0, 0, 1);
    assert(tex_finis == finis_before + 2);
    invoke("nvnTextureGetMemoryOffset", TSRC, 0, 0, -1);
    assert(invoke("nvnTextureGetMemoryOffset", TCOP, 0, 0, 1) == 12288);
    invoke("nvnTextureFinalize", TCOP, 0, 0, 1);
    assert(tex_finis == finis_before + 3);
    invoke("nvnTextureFinalize", TCOP, 0, 0, -1);
    // A copy whose backing pool was finalized and recycled at the same address must fail closed.
    invoke("nvnWindowFinalize", WIN, 0, 0, 1);
    invoke("nvnTextureFinalize", T0, 0, 0, 1);
    invoke("nvnTextureFinalize", T1, 0, 0, 1);
    invoke("nvnTexturePoolFinalize", TP, 0, 0, 1);
    invoke("nvnTextureBuilderSetStorage", TBCOPY, POOL, 4096, 1);
    assert(invoke("nvnTextureInitialize", TSRC, TBCOPY, 0, 1) == 1);
    memcpy(h->window + TCOP, h->window + TSRC, 0xC0);
    CALL(Finalize, POOL, 0, 0);
    assert(CALL(Initialize, POOL, BUILDER, 0));
    invoke("nvnTextureGetMemoryOffset", TCOP, 0, 0, -1);
    active = NULL;
    nxhost_arm32_close(h);
    assert(!live_win && win_finis == 1 && tex_finis == 9 && !live && !live_dev);
    puts("PASS texture builder, value-copy ownership/rematerialize, 5-arg stack swizzle/crop, views, window and shutdown");
}

static void dispatch_nvn(NxArm32 *h, const char *name, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    strcpy((char *)h->window + HEAP, name);
    arm32_ctx_t *cpu = &active->cpu;
    cpu->r[0] = HEAP;
    assert(a32_boot_nvn(&h->bindings, (void *)resolve_test, cpu->r) == 1 && cpu->r[0]);
    uint32_t slot = (cpu->r[0] - ARM32_HLE_BASE) / 4;
    cpu->r[0] = a; cpu->r[1] = b; cpu->r[2] = c; cpu->r[3] = d;
    arm32_hle_dispatch(slot, cpu);
}

// Resolve once on the main thread. Each worker has its own guest stack,
// objects and argument arrays. They intentionally share a queue and texture.
enum { ROUNDS = 64, SPILL = 2048, CTEX = HEAP + 300000, CCOPY = CTEX + 256,
       CPOOL = CTEX + 512, CBUILDER = CTEX + 768, CBASE = HEAP + 393216, CSTEP = 32768 };
static struct {
    uint32_t blend, depth, bind, begin, draw, rt, end, submit, finish, present, init, fini;
    uint32_t cmd_init, cmd_fini, set_cb, set_cbdata;
    uint32_t queue, window;
    unsigned ready, go, targets, submitted, spills, retries, finished, trigger_oom;
    unsigned cmd_inits, cmd_finis;
} race;

static NVNboolean race_cmd_init(NVNcommandBuffer *c, NVNdevice *d) {
    assert(c && d == live_dev);
    memset(c, 0, sizeof(cmd_t));
    ((cmd_t *)c)->magic = MAGIC('C', 'M', 'D', 'B');
    ((cmd_t *)c)->dev = d;
    __atomic_fetch_add(&race.cmd_inits, 1u, __ATOMIC_RELAXED);
    return 1;
}
static void race_cmd_fini(NVNcommandBuffer *c) {
    assert(c && ((cmd_t *)c)->magic == MAGIC('C', 'M', 'D', 'B'));
    ((cmd_t *)c)->magic = 0;
    __atomic_fetch_add(&race.cmd_finis, 1u, __ATOMIC_RELAXED);
}
static void race_blend(NVNblendState *s) { assert(s && gfx_lock_mode == 1); }
static void race_depth(NVNdepthStencilState *s) { assert(s && gfx_lock_mode == 1); }
static void race_bind(NVNcommandBuffer *c, const NVNblendState *s) {
    assert(c && s && gfx_lock_mode == 1);
}
static void race_draw(NVNcommandBuffer *c, NVNdrawPrimitive mode, int start, int count) {
    assert(c && (int)mode == 4 && !start && count == 3 && gfx_lock_mode == 1);
}
static void race_targets(NVNcommandBuffer *c, int n, const NVNtexture *const *colors,
                         const NVNtextureView *const *views, const NVNtexture *depth,
                         const NVNtextureView *dv) {
    assert(c && n == 1 && colors && colors[0] && !views && !depth && !dv);
    assert(((const tex_t *)colors[0])->off == 8192);
    __atomic_fetch_add(&race.targets, 1u, __ATOMIC_RELAXED);
}
static NVNcommandHandle race_end(NVNcommandBuffer *c) {
    assert(gfx_lock_mode == 1);
    cmd_t *o = (cmd_t *)c;
    if (o->cb && __atomic_exchange_n(&race.trigger_oom, 0u, __ATOMIC_ACQ_REL))
        o->cb(c, NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY, 512, o->cb_data);
    o->recording = 0;
    return (uintptr_t)(active->host->window + STORAGE + 16384 + active->rd_slot * 64);
}
static void race_submit(NVNqueue *q, int n, const NVNcommandHandle *handles) {
    assert(q == live_queue && !gfx_lock_mode && n > 0);
    uintptr_t first = (uintptr_t)(active->host->window + STORAGE + 16384 + 64);
    for (int i = 0; i < n; ++i) assert(handles[i] == first || handles[i] == first + 64);
    if (n >= SPILL) ++race.spills;
    race.submitted += (unsigned)n;
}
static void race_finish(NVNqueue *q) {
    assert(q == live_queue && !gfx_lock_mode);
    ++race.finished;
}
static void *race_resolve(const char *name) {
#define MOCK(n, fn) if (!strcmp(name, "nvn" #n)) return (void *)fn
    MOCK(CommandBufferInitialize, race_cmd_init);
    MOCK(CommandBufferFinalize, race_cmd_fini);
    MOCK(BlendStateSetDefaults, race_blend);
    MOCK(DepthStencilStateSetDefaults, race_depth);
    MOCK(CommandBufferBindBlendState, race_bind);
    MOCK(CommandBufferDrawArrays, race_draw);
    MOCK(CommandBufferSetRenderTargets, race_targets);
    MOCK(CommandBufferEndRecording, race_end);
    MOCK(QueueSubmitCommands, race_submit);
    MOCK(QueueFinish, race_finish);
#undef MOCK
    return resolve_test(name);
}
static uint32_t race_slot(NxArm32 *h, const char *name, int rd) {
    strcpy((char *)h->window + HEAP, name);
    uint32_t regs[16] = {HEAP};
    assert(a32_boot_nvn(&h->bindings, (void *)race_resolve, regs) == 1 && regs[0]);
    uint32_t slot = (regs[0] - ARM32_HLE_BASE) / 4;
    assert(a32_slot_is_read_only(slot) == rd);
    return slot;
}
static uint32_t race_call(uint32_t slot, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    uint32_t *r = active->cpu.r;
    r[0] = a; r[1] = b; r[2] = c; r[3] = d;
    arm32_hle_dispatch(slot, &active->cpu);
    return r[0];
}
static void *record_worker(void *arg) {
    active = arg;
    NxArm32 *h = active->host;
    uint32_t cmd = CBASE + CSTEP * active->rd_slot, arr = cmd + 2048;
    active->cpu.r[13] = cmd + 1024;
    uint32_t copy = CCOPY;
    memcpy(h->window + cmd + 1536, &copy, sizeof copy);
    active->timing.start = monotonic_ns();
    gfx_rdlock(h, active);
    __atomic_fetch_add(&race.ready, 1u, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&race.go, __ATOMIC_ACQUIRE)) sched_yield();
    gfx_rdunlock(h, active);
    for (int k = 0; k < ROUNDS; ++k) {
        race_call(race.blend, cmd + 512, 0, 0, 0);
        race_call(race.depth, cmd + 768, 0, 0, 0);
        race_call(race.begin, cmd, 0, 0, 0);
        race_call(race.bind, cmd, cmd + 512, 0, 0);
        race_call(race.rt, cmd, 1, cmd + 1536, 0);
        race_call(race.draw, cmd, 4, 0, 3);
        race_call(race.end, cmd, 0, 0, 0);
        uint64_t handle = ((uint64_t)active->cpu.r[1] << 32) | active->cpu.r[0];
        unsigned n = k == 1 ? SPILL : 1;
        for (unsigned i = 0; i < n; ++i) memcpy(h->window + arr + i * 8, &handle, 8);
        race_call(race.submit, race.queue, n, arr, 0);
        assert(!strcmp(a32_last_nvn_name(), "nvnQueueSubmitCommands"));
    }
    __atomic_fetch_add(&race.retries, gfx_stats.retries, __ATOMIC_RELAXED);
    active = NULL;
    return NULL;
}
// The two worker threads exist now: their slots join the writer's set, as CreateThread does
static void use_two_workers(NxArm32 *h) {
    assert(h->gfx_slots == 1 && !gfx_trywrlock(h) && h->gfx_held == 1);   // only the main thread's slot so far
    for (unsigned i = 0; i < 2; ++i) gfx_slot_used(h, h->workers[i].thread.rd_slot);
    assert(h->gfx_slots == 3 && h->gfx_held == 1);   // the writer releases what it took
    gfx_wrunlock(h);
    assert(!pthread_mutex_trylock(&h->gfx_rd_locks[0].mu));
    pthread_mutex_unlock(&h->gfx_rd_locks[0].mu);
}
static void test_contention(NxArm32 *h, uint32_t q, uint32_t win, uint32_t tb) {
    h->writer_stats = 1;
    race.queue = q;
    race.window = win;
    invoke("nvnTextureBuilderSetStorage", tb, POOL, 8192, 1);
    assert(invoke("nvnTextureInitialize", CTEX, tb, 0, 1));
    memcpy(h->window + CCOPY, h->window + CTEX, 0xc0);
    invoke("nvnTextureFinalize", CTEX, 0, 0, 1);
    CALL(BuilderSetDefaults, CBUILDER, 0, 0);
    CALL(BuilderSetDevice, CBUILDER, DEVICE, 0);
    CALL(BuilderSetStorage, CBUILDER, 0, SIZE);
    CALL(BuilderSetFlags, CBUILDER, NVN_MEMORY_POOL_FLAGS_VIRTUAL, 0);
    for (unsigned i = 1; i <= 2; ++i)
        assert(invoke("nvnCommandBufferInitialize", CBASE + i * CSTEP, DEVICE, 0, 1));
#define SLOT(field, name, rd) race.field = race_slot(h, "nvn" #name, rd)
    SLOT(blend, BlendStateSetDefaults, 1);
    SLOT(depth, DepthStencilStateSetDefaults, 1);
    SLOT(begin, CommandBufferBeginRecording, 1);
    SLOT(bind, CommandBufferBindBlendState, 1);
    SLOT(rt, CommandBufferSetRenderTargets, 1);
    SLOT(draw, CommandBufferDrawArrays, 1);
    SLOT(end, CommandBufferEndRecording, 1);
    SLOT(submit, QueueSubmitCommands, 1);
    SLOT(finish, QueueFinish, 0);
    SLOT(present, QueuePresentTexture, 0);
    SLOT(init, MemoryPoolInitialize, 0);
    SLOT(fini, MemoryPoolFinalize, 0);
#undef SLOT
    unsigned before = h->bindings.tex_remat_logs;
    pthread_t threads[2];
    virtual_builder = 1;
    use_two_workers(h);
    for (unsigned i = 0; i < 2; ++i) {
        GuestThread *t = &h->workers[i].thread;
        t->host = h;
        t->handle = 0x1002 + i;
        assert(t->rd_slot == i + 1);
        assert(!pthread_create(&threads[i], NULL, record_worker, t));
    }
    while (__atomic_load_n(&race.ready, __ATOMIC_ACQUIRE) != 2) sched_yield();
    assert(gfx_trywrlock(h) == EBUSY);
    // Failed acquisition rolled back both the writer and slot zero.
    assert(!pthread_mutex_trylock(&h->gfx_wr_lock));
    pthread_mutex_unlock(&h->gfx_wr_lock);
    assert(!pthread_mutex_trylock(&h->gfx_rd_locks[0].mu));
    gfx_rdunlock(h, active);
    __atomic_store_n(&race.go, 1u, __ATOMIC_RELEASE);
    for (int i = 0; i < 8; ++i) {
        assert(race_call(race.init, CPOOL, CBUILDER, 0, 0));
        race_call(race.fini, CPOOL, 0, 0, 0);
        race_call(race.present, q, win, 1, 0);
        race_call(race.finish, q, 0, 0, 0);
    }
    for (int i = 0; i < 2; ++i) assert(!pthread_join(threads[i], NULL));
    virtual_builder = 0;
    race_call(race.finish, q, 0, 0, 0);
    assert(race.targets == 2 * ROUNDS && race.retries >= 1 && race.retries <= 2);
    assert(h->bindings.tex_remat_logs == before + 1);
    assert(race.finished == 9 && race.spills == 2 && race.submitted == 2 * (ROUNDS - 1 + SPILL));
    unsigned rt_retries = 0, submit_completions = 0;
    for (unsigned i = 0; i < 2; ++i) {
        GuestThread *t = &h->workers[i].thread;
        assert(t->writer_log && !t->writer_span);
        rt_retries += t->writer_log->slots[WR_RETRY][race.rt - A32_NVN_FIRST].calls;
        submit_completions += t->writer_log->slots[WR_COMPLETE][race.submit - A32_NVN_FIRST].calls;
        writer_report(t, monotonic_ns());
        free(t->writer_log);
        t->writer_log = NULL;
    }
    assert(rt_retries == race.retries && submit_completions == 2);
    assert(active->writer_log && !active->writer_span);
    unsigned finish = race.finish - A32_NVN_FIRST;
    assert(active->writer_log->slots[WR_DIRECT][finish].calls == 9);
    assert(active->writer_log->slots[WR_COMPLETE][finish].calls == 9);
    writer_report(active, monotonic_ns());
    free(active->writer_log);
    active->writer_log = NULL;
    puts("PASS writer diagnostics separate direct, retry and completion on three guest threads");
    assert(!gfx_trywrlock(h));
    gfx_wrunlock(h);
    active = NULL;
    nxhost_arm32_close(h);
    puts("PASS concurrent ARM32 recording, exclusive retry, queue batching, spills and writer rollback");
}

static void race_pin_cb(uint32_t pc, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) {
    assert(pc == 0x00401000u && r1 == NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY &&
           r2 == 512 && r3 == 0x12345678u);
    NxArm32 *h = active->host;
    assert(gfx_lock_mode == 1);
    gfx_lock_mode = 0;
    gfx_rdunlock(h, active);
    race_call(race.cmd_fini, r0, 0, 0, 0);
    assert(race_call(race.init, CPOOL, CBUILDER, 0, 0) == 1);
    race_call(race.fini, CPOOL, 0, 0, 0);
    gfx_rdlock(h, active);
    gfx_lock_mode = 1;
}

static void *lifecycle_worker(void *arg) {
    active = arg;
    NxArm32 *h = active->host;
    uint32_t c0 = CBASE + active->rd_slot * CSTEP, c1 = c0 + 0x40000;
    active->cpu.r[13] = c0 + 1024;
    active->timing.start = monotonic_ns();
    __atomic_fetch_add(&race.ready, 1u, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&race.go, __ATOMIC_ACQUIRE)) sched_yield();
    for (int k = 0; k < ROUNDS; ++k) {
        uint32_t addrs[2] = {c0, c1};
        for (int a = 0; a < 2; ++a) {
            uint32_t c = addrs[a];
            assert(race_call(race.cmd_init, c, DEVICE, 0, 0) == 1);
            race_call(race.begin, c, 0, 0, 0);
            race_call(race.draw, c, 4, 0, 3);
            race_call(race.end, c, 0, 0, 0);
            race_call(race.cmd_fini, c, 0, 0, 0);
        }
    }
    (void)h;
    active = NULL;
    return NULL;
}

static void test_cmd_lifecycle_contention(NxArm32 *h) {
    enum { QB = HEAP + 131072, QOBJ = HEAP + 196608, TB = QOBJ + 16384, T0 = TB + 256,
           T1 = TB + 768, WB = TB + 1280, TARR = TB + 1536, WIN = TB + 1792,
           ARENA = HEAP + 524288 };
    memset(&race, 0, sizeof race);
    virtual_builder = 0;
    live = virtual_live = NULL;
    live_queue = NULL;
    live_win = NULL;
    live_tex[0] = live_tex[1] = NULL;
    tex_inits = tex_finis = 0;
    h->bindings.sdk_major = 8;
    h->bindings.native_window = &win_dummy;
    assert(CALL(Initialize, POOL, BUILDER, 0));
    invoke("nvnQueueBuilderSetDevice", QB, DEVICE, 0, 1);
    invoke("nvnQueueBuilderSetDefaults", QB, 0, 0, 1);
    assert(invoke("nvnQueueInitialize", QOBJ, QB, 0, 1) && live_queue);
    invoke("nvnTextureBuilderSetDevice", TB, DEVICE, 0, 1);
    invoke("nvnTextureBuilderSetDefaults", TB, 0, 0, 1);
    invoke("nvnTextureBuilderSetFlags", TB, 1, 0, 1);
    invoke("nvnTextureBuilderSetSize2D", TB, 32, 32, 1);
    invoke("nvnTextureBuilderSetFormat", TB, 0x25, 0, 1);
    invoke("nvnTextureBuilderSetStorage", TB, POOL, 0, 1);
    assert(invoke("nvnTextureInitialize", T0, TB, 0, 1));
    invoke("nvnTextureBuilderSetStorage", TB, POOL, 4096, 1);
    assert(invoke("nvnTextureInitialize", T1, TB, 0, 1));
    invoke("nvnWindowBuilderSetDevice", WB, DEVICE, 0, 1);
    invoke("nvnWindowBuilderSetDefaults", WB, 0, 0, 1);
    invoke("nvnWindowBuilderSetNativeWindow", WB, A32_VI_WINDOW_TOKEN, 0, 1);
    invoke("nvnWindowBuilderSetPresentInterval", WB, 2, 0, 1);
    uint32_t tptrs[2] = {T0, T1};
    memcpy(h->window + TARR, tptrs, sizeof tptrs);
    invoke("nvnWindowBuilderSetTextures", WB, 2, TARR, 1);
    assert(invoke("nvnWindowInitialize", WIN, WB, 0, 1) && live_win);
    CALL(BuilderSetDefaults, CBUILDER, 0, 0);
    CALL(BuilderSetDevice, CBUILDER, DEVICE, 0);
    CALL(BuilderSetStorage, CBUILDER, 0, SIZE);
    CALL(BuilderSetFlags, CBUILDER, NVN_MEMORY_POOL_FLAGS_VIRTUAL, 0);
    virtual_builder = 1;
#define SLOT(field, name, rd) race.field = race_slot(h, "nvn" #name, rd)
    SLOT(cmd_fini, CommandBufferFinalize, 1);
    SLOT(cmd_init, CommandBufferInitialize, 1);
    SLOT(set_cb, CommandBufferSetMemoryCallback, 1);
    SLOT(set_cbdata, CommandBufferSetMemoryCallbackData, 1);
    SLOT(begin, CommandBufferBeginRecording, 1);
    SLOT(draw, CommandBufferDrawArrays, 1);
    SLOT(end, CommandBufferEndRecording, 1);
    SLOT(present, QueuePresentTexture, 0);
    SLOT(finish, QueueFinish, 0);
    SLOT(init, MemoryPoolInitialize, 0);
    SLOT(fini, MemoryPoolFinalize, 0);
#undef SLOT
    pthread_t threads[2];
    use_two_workers(h);
    for (unsigned i = 0; i < 2; ++i) {
        GuestThread *t = &h->workers[i].thread;
        t->host = h;
        assert(!pthread_create(&threads[i], NULL, lifecycle_worker, t));
    }
    while (__atomic_load_n(&race.ready, __ATOMIC_ACQUIRE) != 2) sched_yield();
    __atomic_store_n(&race.go, 1u, __ATOMIC_RELEASE);
    for (int i = 0; i < 16; ++i) {
        assert(race_call(race.init, CPOOL, CBUILDER, 0, 0) == 1);
        race_call(race.fini, CPOOL, 0, 0, 0);
        race_call(race.present, QOBJ, WIN, 1, 0);
        race_call(race.finish, QOBJ, 0, 0, 0);
    }
    for (int i = 0; i < 2; ++i) assert(!pthread_join(threads[i], NULL));
    assert(race_call(race.init, CPOOL, CBUILDER, 0, 0) == 1);
    race_call(race.fini, CPOOL, 0, 0, 0);
    assert(race.cmd_inits == 4 * ROUNDS && race.cmd_finis == 4 * ROUNDS);
    assert(!h->bindings.cmd_count && !h->bindings.retired_cmd_count);
    assert(h->bindings.diag.cmd_init_ro > 0 && h->bindings.diag.cmd_fini_ro > 0);
    assert(h->bindings.diag.cmd_retired > 0 && h->bindings.diag.cmd_freed > 0);
    // Callback pin protection across dropped read lock + concurrent finalize & writer drain.
    h->bindings.callback = race_pin_cb;
    assert(race_call(race.cmd_init, CBASE, DEVICE, 0, 0) == 1);
    race_call(race.set_cbdata, CBASE, 0x12345678u, 0, 0);
    race_call(race.set_cb, CBASE, 0x00401000u, 0, 0);
    race_call(race.begin, CBASE, 0, 0, 0);
    __atomic_store_n(&race.trigger_oom, 1u, __ATOMIC_RELEASE);
    race_call(race.end, CBASE, 0, 0, 0);
    assert(h->bindings.diag.cmd_pin_skips >= 1 && h->bindings.retired_cmd_count == 1);
    assert(race_call(race.init, CPOOL, CBUILDER, 0, 0) == 1);
    race_call(race.fini, CPOOL, 0, 0, 0);
    assert(!h->bindings.retired_cmd_count);
    // Two command buffers in one hash chain, then a cross-block shifted overlap: the
    // neighbour scan must see block - 1 under the hash. Consecutive blocks spread evenly,
    // so a shared chain needs more than 8192 blocks: grow this host's heap to 6 MiB and
    // search past the arena (pigeonhole over 18432 blocks).
    h->memory.pool = 6u << 20;
    assert(!memory_service(h, 1, (uint32_t[]){0, 6u << 20, 0, 0}));
    enum { SPAN_FIRST = (ARENA + (1u << 20)) >> 8, SPAN_END = (HEAP + (6u << 20) - 4096) >> 8 };
    static uint32_t seen[8192];
    memset(seen, 0, sizeof seen);
    uint32_t x = 0, y = 0;
    for (uint32_t blk = SPAN_FIRST; blk < SPAN_END && !y; ++blk) {
        unsigned bk = a32_hash_block(blk);
        if (seen[bk]) { x = seen[bk] << 8; y = blk << 8; }
        else seen[bk] = blk;
    }
    assert(x && y && y - x >= 512);
    unsigned count_before = h->bindings.cmd_count;
    assert(race_call(race.cmd_init, x, DEVICE, 0, 0) == 1);
    assert(race_call(race.cmd_init, y, DEVICE, 0, 0) == 1);
    assert(h->bindings.cmd_count == count_before + 2);
    race_call(race.begin, y, 0, 0, 0);
    race_call(race.draw, y, 4, 0, 3);
    race_call(race.end, y, 0, 0, 0);
    race_call(race.cmd_fini, x, 0, 0, 0);
    race_call(race.begin, y, 0, 0, 0);
    race_call(race.end, y, 0, 0, 0);
    race_call(race.cmd_fini, y, 0, 0, 0);
    assert(h->bindings.cmd_count == count_before);
    assert(race_call(race.cmd_init, x + 0xF0, DEVICE, 0, 0) == 1);
    unsigned wr_cross = h->bindings.diag.cmd_init_wr;
    assert(race_call(race.cmd_init, x + 0x110, DEVICE, 0, 0) == 1);
    assert(h->bindings.cmd_count == count_before + 1 && h->bindings.diag.cmd_init_wr == wr_cross + 1);
    race_call(race.cmd_fini, x + 0x110, 0, 0, 0);
    assert(h->bindings.cmd_count == count_before);
    // Shifted-overlap and 4096-eviction fallbacks via arm32_hle_dispatch.
    assert(race_call(race.cmd_init, CBASE, DEVICE, 0, 0) == 1);
    unsigned wr_before = h->bindings.diag.cmd_init_wr;
    assert(race_call(race.cmd_init, CBASE + 32, DEVICE, 0, 0) == 1);
    assert(h->bindings.cmd_count == 1 && h->bindings.diag.cmd_init_wr == wr_before + 1);
    for (unsigned i = 0; i < 4095; ++i)
        assert(race_call(race.cmd_init, ARENA + i * 256u, DEVICE, 0, 0) == 1);
    assert(h->bindings.cmd_count == 4096);
    wr_before = h->bindings.diag.cmd_init_wr;
    assert(race_call(race.cmd_init, ARENA + 4095u * 256u, DEVICE, 0, 0) == 1);
    assert(h->bindings.cmd_count == 4096 && h->bindings.diag.cmd_init_wr == wr_before + 1);
    // Teardown with a deferred wrapper still queued on retired_cmds.
    race_call(race.cmd_fini, ARENA, 0, 0, 0);
    assert(h->bindings.retired_cmd_count == 1 && h->bindings.retired_cmds);
    virtual_builder = 0;
    active = NULL;
    a32_close_pools(&h->bindings);
    assert(!h->bindings.retired_cmds && !h->bindings.retired_cmd_count);
    nxhost_arm32_close(h);
    assert(!live_dev && !live_queue && !live_win && !live);
    assert(race.cmd_inits == race.cmd_finis);
    puts("PASS concurrent command buffer Initialize/Finalize, deferred reclaim, pin safety and teardown");
}

static void test_syncs(NxArm32 *h, int contention) {
    enum { QB = HEAP + 131072, QOBJ = HEAP + 196608, TB = QOBJ + 16384, T0 = TB + 256,
           T1 = TB + 768, WB = TB + 1280, TARR = TB + 1536, WIN = TB + 1792,
           SYNC = TB + 2560, BB = TB + 2816, BBCOPY = TB + 2944, BUF = TB + 3072,
           EB = TB + 3328, EV = TB + 3456, OUT = TB + 3712 };
    h->bindings.sdk_major = 8;
    h->bindings.native_window = &win_dummy;
    assert(CALL(Initialize, POOL, BUILDER, 0));
    // Create queue, two textures, and a window.
    invoke("nvnQueueBuilderSetDevice", QB, DEVICE, 0, 1);
    invoke("nvnQueueBuilderSetDefaults", QB, 0, 0, 1);
    assert(invoke("nvnQueueInitialize", QOBJ, QB, 0, 1) && live_queue);
    invoke("nvnTextureBuilderSetDevice", TB, DEVICE, 0, 1);
    invoke("nvnTextureBuilderSetDefaults", TB, 0, 0, 1);
    invoke("nvnTextureBuilderSetFlags", TB, 1, 0, 1);
    invoke("nvnTextureBuilderSetSize2D", TB, 32, 32, 1);
    invoke("nvnTextureBuilderSetFormat", TB, 0x25, 0, 1);
    invoke("nvnTextureBuilderSetStorage", TB, POOL, 0, 1);
    assert(invoke("nvnTextureInitialize", T0, TB, 0, 1));
    invoke("nvnTextureBuilderSetStorage", TB, POOL, 4096, 1);
    assert(invoke("nvnTextureInitialize", T1, TB, 0, 1));
    invoke("nvnWindowBuilderSetDevice", WB, DEVICE, 0, 1);
    invoke("nvnWindowBuilderSetDefaults", WB, 0, 0, 1);
    invoke("nvnWindowBuilderSetNativeWindow", WB, A32_VI_WINDOW_TOKEN, 0, 1);
    invoke("nvnWindowBuilderSetPresentInterval", WB, 2, 0, 1);
    uint32_t tptrs[2] = {T0, T1};
    memcpy(h->window + TARR, tptrs, sizeof tptrs);
    invoke("nvnWindowBuilderSetTextures", WB, 2, TARR, 1);
    assert(invoke("nvnWindowInitialize", WIN, WB, 0, 1) && live_win);
    if (contention) { test_contention(h, QOBJ, WIN, TB); return; }
    // Sync init, in-place re-init, fence, queue wait, and unlocked AAPCS32 64-bit timeout SyncWait.
    invoke("nvnSyncInitialize", SYNC, DEVICE + 4, 0, -1);
    assert(invoke("nvnSyncInitialize", SYNC, DEVICE, 0, 1) && live_sync && sync_inits == 1);
    assert(invoke("nvnSyncInitialize", SYNC, DEVICE, 0, 1) && sync_inits == 2 && sync_finis == 1);
    invoke("nvnSyncSetDebugLabel", SYNC, HEAP, 0, 1);
    invoke4("nvnQueueFenceSync", QOBJ, SYNC, 1, 2, 1);
    assert(invoke("nvnQueueWaitSync", QOBJ, SYNC, 0, 1) == 1);
    dispatch_nvn(h, "nvnSyncWait", SYNC, 0xdeadbeefu, 0x89abcdefu, 0x01234567u);
    assert(active->cpu.r[0] == NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED && sync_waits == 1);
    // Unlocked WindowAcquireTexture, QueueAcquireTexture, and PresentTexture.
    dispatch_nvn(h, "nvnWindowAcquireTexture", WIN, SYNC, OUT, 0);
    assert(active->cpu.r[0] == NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_SUCCESS && rd(h->window + OUT) == 1);
    dispatch_nvn(h, "nvnQueueAcquireTexture", QOBJ, WIN, OUT, 0);
    assert(active->cpu.r[0] == 0 && rd(h->window + OUT) == 0);
    invoke("nvnQueuePresentTexture", QOBJ, WIN, UINT32_MAX, -1);
    invoke("nvnQueuePresentTexture", QOBJ, WIN, 2, -1);
    assert(!h->bindings.diag_presents);
    dispatch_nvn(h, "nvnQueuePresentTexture", QOBJ, WIN, 1, 0);
    assert(h->bindings.diag_presents == 1 && active->timing.start);
    assert(!h->bindings.diag.finds && !h->bindings.diag.submits);
    assert(win_acqs == 1 && q_acqs == 1 && presents == 1 && sync_fences == 1 && sync_qwaits == 1);
    dispatch_nvn(h, "nvnSyncWait", SYNC, 0xdeadbeefu, 0x89abcdefu, 0x01234567u);
    assert(active->timing.calls == 1 && active->timing.hle >= active->timing.wait);
    h->bindings.diag_presents = A32_DIAG_LIMIT - 1;
    dispatch_nvn(h, "nvnQueuePresentTexture", QOBJ, WIN, 1, 0);
    assert(h->bindings.diag_presents == A32_DIAG_LIMIT && !active->timing.start);
    dispatch_nvn(h, "nvnQueuePresentTexture", QOBJ, WIN, 1, 0);
    assert(h->bindings.diag_presents == A32_DIAG_LIMIT && presents == 3);
    // Buffer builder (device preserved across SetDefaults, copy survival) & Buffer operations.
    invoke("nvnBufferBuilderSetDevice", BB, DEVICE, 0, 1);
    invoke("nvnBufferBuilderSetDefaults", BB, 0, 0, 1);
    assert(invoke("nvnBufferBuilderGetDevice", BB, 0, 0, 1) == DEVICE);
    invoke4("nvnBufferBuilderSetStorage", BB, POOL, 4096, 8192, 1);
    memcpy(h->window + BBCOPY, h->window + BB, sizeof(NVNbufferBuilder));
    invoke("nvnBufferBuilderSetDefaults", BB, 0, 0, 1);
    assert(invoke("nvnBufferBuilderGetMemoryPool", BBCOPY, 0, 0, 1) == POOL);
    assert(invoke("nvnBufferBuilderGetMemoryOffset", BBCOPY, 0, 0, 1) == 4096);
    assert(invoke("nvnBufferBuilderGetSize", BBCOPY, 0, 0, 1) == 8192);
    assert(invoke("nvnBufferInitialize", BUF, BBCOPY, 0, 1) && live_buf && buf_inits == 1);
    assert(invoke("nvnBufferInitialize", BUF, BBCOPY, 0, 1) && buf_inits == 2 && buf_finis == 1);
    invoke("nvnBufferSetDebugLabel", BUF, HEAP, 0, 1);
    assert(invoke("nvnBufferMap", BUF, 0, 0, 1) == STORAGE + 4096);
    assert(invoke("nvnBufferGetAddress", BUF, 0, 0, 1) == STORAGE + 4096);
    {
        // Map/GetAddress check the buffer's span (pool pages 1-2), not the whole pool.
        uint8_t *kind = h->memory.kind;
        uint32_t outside = (STORAGE + SIZE - 1) / A32_PAGE, inside = (STORAGE + 8192) / A32_PAGE;
        uint8_t saved = kind[outside];
        kind[outside] = 0; // FREE
        assert(invoke("nvnBufferMap", BUF, 0, 0, 1) == STORAGE + 4096);
        assert(invoke("nvnBufferGetAddress", BUF, 0, 0, 1) == STORAGE + 4096);
        kind[outside] = saved;
        saved = kind[inside];
        kind[inside] = 0;
        invoke("nvnBufferMap", BUF, 0, 0, -1);
        invoke("nvnBufferGetAddress", BUF, 0, 0, -1);
        kind[inside] = saved;
        assert(invoke("nvnBufferMap", BUF, 0, 0, 1) == STORAGE + 4096);
    }
    assert(invoke("nvnBufferGetMemoryPool", BUF, 0, 0, 1) == POOL);
    assert(invoke("nvnBufferGetMemoryOffset", BUF, 0, 0, 1) == 4096);
    assert(invoke("nvnBufferGetSize", BUF, 0, 0, 1) == 8192);
    invoke("nvnBufferFlushMappedRange", BUF, 64, 128, 1);
    invoke("nvnBufferInvalidateMappedRange", BUF, 64, 128, 1);
    invoke("nvnBufferFlushMappedRange", BUF, 8192, 1, -1);
    assert(buf_flushes == 2);
    dispatch_nvn(h, "nvnBufferGetDebugID", BUF, 0, 0, 0);
    assert(active->cpu.r[0] == 0x55667788u && active->cpu.r[1] == 0x11223344u);
    // A buffer the game abandoned without nvnBufferFinalize, its memory reused for a new buffer
    // object 4 bytes earlier (Pikmin 3 Deluxe at Alph's crash site): the new one initializes, and the
    // abandoned one (its address detached) is still finalized with the pool below.
    assert(invoke("nvnBufferInitialize", BUF + 68, BBCOPY, 0, 1));
    assert(invoke("nvnBufferInitialize", BUF + 64, BBCOPY, 0, 1));
    assert(invoke("nvnBufferGetSize", BUF + 64, 0, 0, 1) == 8192);
    invoke("nvnBufferFinalize", BUF + 64, 0, 0, 1);
    // At the sweep count, buffer records the game is done with are released (Pikmin 3 Deluxe
    // reached 65,536 records loading day 2): BUF keeps its stamp and stays; the record left at
    // BUF+68 above and one whose memory the game overwrote go.
    h->bindings.buffer_sweep_at = 3;
    assert(invoke("nvnBufferInitialize", BUF + 192, BBCOPY, 0, 1));
    assert(h->bindings.buffer_count == 3);
    memset(h->window + BUF + 192, 0, sizeof(NVNbuffer));
    assert(invoke("nvnBufferInitialize", BUF + 128, BBCOPY, 0, 1));
    assert(h->bindings.buffer_count == 2 && h->bindings.buffer_sweep_at == 65536);
    assert(invoke("nvnBufferGetSize", BUF, 0, 0, 1) == 8192);
    invoke("nvnBufferGetSize", BUF + 192, 0, 0, -1);
    invoke("nvnBufferFinalize", BUF + 128, 0, 0, 1);
    {
        // Many live buffers (Pikmin 3 Deluxe keeps 65,536 in play): the token table doubles past 8,192
        // records, every buffer is still found through it, and finalizing them leaves the others intact.
        enum { MANY = 10000, FIRST = HEAP + (1u << 20), STEP = 64 };
        unsigned base = h->bindings.buffer_count, inits0 = buf_inits, finis0 = buf_finis;
        assert(h->bindings.buf_tok_mask == 8191);
        for (uint32_t i = 0; i < MANY; ++i) assert(invoke("nvnBufferInitialize", FIRST + i * STEP, BBCOPY, 0, 1));
        assert(h->bindings.buffer_count == base + MANY && h->bindings.buf_tok_mask == 16383);
        for (uint32_t i = 0; i < MANY; ++i) assert(invoke("nvnBufferGetSize", FIRST + i * STEP, 0, 0, 1) == 8192);
        for (uint32_t i = 0; i < MANY; i += 2) invoke("nvnBufferFinalize", FIRST + i * STEP, 0, 0, 1);
        for (uint32_t i = 1; i < MANY; i += 2) assert(invoke("nvnBufferGetSize", FIRST + i * STEP, 0, 0, 1) == 8192);
        for (uint32_t i = 0; i < MANY; i += 2) invoke("nvnBufferGetSize", FIRST + i * STEP, 0, 0, -1);
        for (uint32_t i = 1; i < MANY; i += 2) invoke("nvnBufferFinalize", FIRST + i * STEP, 0, 0, 1);
        assert(h->bindings.buffer_count == base && invoke("nvnBufferGetSize", BUF, 0, 0, 1) == 8192);
        assert(buf_inits == inits0 + MANY && buf_finis == finis0 + MANY);
        buf_inits = inits0, buf_finis = finis0;   // the counts checked later cover the buffers around this block
    }
    // A buffer over a texture the game dropped and whose memory it reused (Pikmin 3 Deluxe loading
    // day 3): the texture's address is detached and the buffer initializes. Over a texture that
    // still holds its stamp, the buffer is refused as before.
    invoke("nvnTextureBuilderSetStorage", TB, POOL, 8192, 1);
    assert(invoke("nvnTextureInitialize", TB + 4096, TB, 0, 1));
    assert(invoke("nvnTextureInitialize", TB + 4608, TB, 0, 1));
    invoke("nvnBufferInitialize", TB + 4608 + 0x70, BBCOPY, 0, -1);
    memset(h->window + TB + 4096, 0, 16);
    assert(invoke("nvnBufferInitialize", TB + 4096 + 0x70, BBCOPY, 0, 1));
    invoke("nvnBufferFinalize", TB + 4096 + 0x70, 0, 0, 1);
    invoke("nvnTextureFinalize", TB + 4608, 0, 0, 1);
    BAD(Finalize, POOL, 0, 0); // Window-attached textures hold pool ref.
    // Event builder & Event (64-bit offset in r2:r3, alignment check, signal/get).
    invoke("nvnEventBuilderSetDefaults", EB, 0, 0, 1);
    invoke4("nvnEventBuilderSetStorage", EB, POOL, 255, 0, 1);
    invoke("nvnEventInitialize", EV, EB, 0, -1); // unaligned event offset rejected
    invoke4("nvnEventBuilderSetStorage", EB, POOL, 256, 0, 1);
    invoke("nvnEventBuilderGetStorage", EB, OUT, OUT + 8, 1);
    assert(rd(h->window + OUT) == POOL && rd(h->window + OUT + 8) == 256 && rd(h->window + OUT + 12) == 0);
    assert(invoke("nvnEventInitialize", EV, EB, 0, 1) && live_ev && ev_inits == 1);
    invoke("nvnEventSignal", EV, NVN_EVENT_SIGNAL_MODE_WRITE, 42, 1);
    invoke("nvnEventSignal", EV, NVN_EVENT_SIGNAL_MODE_ADD, 8, 1);
    assert(invoke("nvnEventGetValue", EV, 0, 0, 1) == 50);
    assert(invoke("nvnEventGetMemoryPool", EV, 0, 0, 1) == POOL);
    dispatch_nvn(h, "nvnEventGetMemoryOffset", EV, 0, 0, 0);
    assert(active->cpu.r[0] == 256 && active->cpu.r[1] == 0);
    // Once the window is finalized, finalizing the pool cascades live textures, buffers, and events.
    invoke("nvnWindowFinalize", WIN, 0, 0, 1);
    assert(!live_win && win_finis == 1);
    CALL(Finalize, POOL, 0, 0);
    assert(!live && !live_buf && !live_ev && tex_finis == 4 && buf_finis == 7 && ev_finis == 1);
    // A buffer or texture released with its pool can still have its debug label cleared before its own
    // Finalize (Pikmin 3 Deluxe, loading day 2): a no-op, not an error.
    invoke("nvnBufferSetDebugLabel", BUF, 0, 0, 1);
    invoke("nvnTextureSetDebugLabel", T0, 0, 0, 1);
    // Cascaded child Finalize calls succeed once (reverse C++ destructor order), then reject double-finalize.
    invoke("nvnTextureFinalize", T0, 0, 0, 1);
    invoke("nvnTextureFinalize", T0, 0, 0, -1);
    invoke("nvnTextureFinalize", T1, 0, 0, 1);
    invoke("nvnBufferFinalize", BUF, 0, 0, 1);
    invoke("nvnBufferFinalize", BUF, 0, 0, -1);
    invoke("nvnEventFinalize", EV, 0, 0, 1);
    invoke("nvnEventFinalize", EV, 0, 0, -1);
    // Ordered shutdown releases remaining queue, sync, and device cleanly.
    active = NULL;
    nxhost_arm32_close(h);
    assert(!live_win && !live_queue && !live_sync && !live_buf && !live_ev && !live && !live_dev);
    assert(sync_finis == 2 && buf_finis == 7 && ev_finis == 1 && win_finis == 1 && tex_finis == 4);
    puts("PASS sync/event/buffer bridges, pool-finalize cascade, AAPCS32 64-bit args, unlocked waits and shutdown");
}

static void test_cmds(NxArm32 *h) {
    enum { QB = HEAP + 131072, QOBJ = HEAP + 196608, CMD = QOBJ + 16384,
           CTL = CMD + 1024, HARR = CMD + 4096 };
    h->bindings.callback = mock_guest_cb;
    assert(CALL(Initialize, POOL, BUILDER, 0));
    invoke("nvnQueueBuilderSetDevice", QB, DEVICE, 0, 1);
    invoke("nvnQueueBuilderSetDefaults", QB, 0, 0, 1);
    assert(invoke("nvnQueueInitialize", QOBJ, QB, 0, 1) && live_queue);
    // Init, in-place re-init, debug label, callback registration & getters.
    invoke("nvnCommandBufferInitialize", CMD, DEVICE + 4, 0, -1);
    assert(invoke("nvnCommandBufferInitialize", CMD, DEVICE, 0, 1) && live_cmd && cmd_inits == 1);
    assert(invoke("nvnCommandBufferInitialize", CMD, DEVICE, 0, 1) && cmd_inits == 2 && cmd_finis == 1);
    invoke("nvnCommandBufferSetDebugLabel", CMD, HEAP, 0, 1);
    invoke("nvnCommandBufferSetMemoryCallbackData", CMD, 0x12345678u, 0, 1);
    invoke("nvnCommandBufferSetMemoryCallback", CMD, 0x00401000u, 0, 1);
    assert(invoke("nvnCommandBufferGetMemoryCallback", CMD, 0, 0, 1) == 0x00401000u);
    assert(invoke("nvnCommandBufferGetMemoryCallbackData", CMD, 0, 0, 1) == 0x12345678u);
    // Command & control memory queries and validation.
    invoke4("nvnCommandBufferAddCommandMemory", CMD, POOL, SIZE, 1, -1);
    invoke4("nvnCommandBufferAddCommandMemory", CMD, POOL, 0, 4096, 1);
    invoke("nvnCommandBufferAddControlMemory", CMD, CTL, 2048, 1);
    assert(invoke("nvnCommandBufferGetCommandMemorySize", CMD, 0, 0, 1) == 4096);
    assert(invoke("nvnCommandBufferGetCommandMemoryFree", CMD, 0, 0, 1) == 4096);
    assert(invoke("nvnCommandBufferGetCommandMemoryUsed", CMD, 0, 0, 1) == 0);
    assert(invoke("nvnCommandBufferGetControlMemorySize", CMD, 0, 0, 1) == 2048);
    assert(invoke("nvnCommandBufferGetControlMemoryFree", CMD, 0, 0, 1) == 2048);
    assert(invoke("nvnCommandBufferGetControlMemoryUsed", CMD, 0, 0, 1) == 0);
    // Recording + OOM callback re-entry + tag-1 (guest window) handle encoding.
    invoke("nvnCommandBufferBeginRecording", CMD, 0, 0, 1);
    assert(invoke("nvnCommandBufferIsRecording", CMD, 0, 0, 1) == 1);
    invoke("nvnCommandBufferPushDebugGroup", CMD, HEAP, 0, 1);
    invoke("nvnCommandBufferInsertDebugMarker", CMD, HEAP, 0, 1);
    invoke("nvnCommandBufferPopDebugGroup", CMD, 0, 0, 1);
    assert(!a32_diag_report(0) && a32_diag_report(3) && !a32_diag_report(4));
    assert(a32_diag_report(15) && a32_diag_report(600) && !a32_diag_report(615));
    invoke4("nvnCommandBufferDrawArrays", CMD + 32, 4, 0, 3, -1);
    assert(!h->bindings.diag.draws);
    invoke4("nvnCommandBufferDrawArrays", CMD, 4, 0, 3, 1);
    assert(h->bindings.diag.draws == 1 && h->bindings.diag.finds > 0);
    invoke("nvnCommandBufferSetRenderEnable", CMD, 0, 0, 1);
    invoke("nvnCommandBufferSetRenderEnable", CMD, 1, 0, 1);
    unsigned translations = h->bindings.diag.translations;
    invoke4("nvnCommandBufferSetRenderEnableConditional", CMD, 0, STORAGE + SIZE + 32, 0, -1);
    assert(h->bindings.diag.conditional == 0);
    invoke4("nvnCommandBufferSetRenderEnableConditional", CMD, 0, STORAGE + 32, 0, 1);
    assert(h->bindings.diag.disable == 1 && h->bindings.diag.conditional == 1);
    assert(h->bindings.diag.translations == translations + 2 && !h->bindings.diag.virtual_hits);
    cmd_trigger_oom = 1;
    dispatch_nvn(h, "nvnCommandBufferEndRecording", CMD, 0, 0, 0);
    uint64_t h_guest = ((uint64_t)active->cpu.r[1] << 32) | active->cpu.r[0];
    assert(cmd_oom_cbs == 1 && h_guest == ((1ULL << 32) | (STORAGE + 8192)));
    assert(invoke("nvnCommandBufferIsRecording", CMD, 0, 0, 1) == 0);
    assert(invoke("nvnCommandBufferGetCommandMemoryUsed", CMD, 0, 0, 1) == 16);
    assert(invoke("nvnCommandBufferGetControlMemoryUsed", CMD, 0, 0, 1) == 32);
    assert(invoke("nvnCommandBufferGetControlMemoryFree", CMD, 0, 0, 1) == 2016);
    assert(invoke("nvnCommandBufferGetControlMemorySize", CMD, 0, 0, 1) == 2048);
    invoke("nvnCommandBufferAddControlMemory", CMD, CTL, 1024, 1);
    assert(invoke("nvnCommandBufferGetControlMemoryUsed", CMD, 0, 0, 1) == 0);
    assert(invoke("nvnCommandBufferGetControlMemoryFree", CMD, 0, 0, 1) == 1024);
    assert(invoke("nvnCommandBufferGetControlMemorySize", CMD, 0, 0, 1) == 1024);
    // Tag-2 (host-lent segment outside 4 GiB window) handle encoding & deduplication.
    invoke4("nvnCommandBufferAddCommandMemory", CMD, 0, 0, 256, 1);
    cmd_use_host_seg = 1;
    dispatch_nvn(h, "nvnCommandBufferEndRecording", CMD, 0, 0, 0);
    uint64_t h_host = ((uint64_t)active->cpu.r[1] << 32) | active->cpu.r[0];
    assert(h_host == ((2ULL << 32) | 0u) && h->bindings.cmd_handle_count == 1);
    dispatch_nvn(h, "nvnCommandBufferEndRecording", CMD, 0, 0, 0);
    uint64_t h_host2 = ((uint64_t)active->cpu.r[1] << 32) | active->cpu.r[0];
    assert(h_host2 == h_host && h->bindings.cmd_handle_count == 1);
    cmd_use_host_seg = 0;
    // CallCommands, CopyCommands, forged-handle rejection, and unlocked QueueSubmitCommands (small & heap >8).
    uint64_t pair[2] = {h_guest, h_host};
    expected_handles[0] = (NVNcommandHandle)(uintptr_t)(h->window + STORAGE + 8192);
    expected_handles[1] = (NVNcommandHandle)(uintptr_t)host_seg_buf;
    expected_handle_n = 2;
    memcpy(h->window + HARR, pair, sizeof pair);
    invoke("nvnCommandBufferCallCommands", CMD, 2, HARR, 1);
    invoke("nvnCommandBufferCopyCommands", CMD, 2, HARR, 1);
    dispatch_nvn(h, "nvnQueueSubmitCommands", QOBJ, 2, HARR, 0);
    assert(cmd_calls == 1 && cmd_copies == 1 && cmd_submits == 0);
    dispatch_nvn(h, "nvnQueueFlush", QOBJ, 0, 0, 0);
    assert(cmd_submits == 1);
    uint64_t forged = (3ULL << 32) | 0u;
    memcpy(h->window + HARR, &forged, sizeof forged);
    invoke("nvnCommandBufferCallCommands", CMD, 1, HARR, -1);
    invoke("nvnQueueSubmitCommands", QOBJ, 1, HARR, -1);
    uint64_t many[10];
    for (int i = 0; i < 10; ++i) {
        many[i] = (i & 1) ? h_host : h_guest;
        expected_handles[i] = (i & 1) ? expected_handles[1] : expected_handles[0];
    }
    expected_handle_n = 10;
    memcpy(h->window + HARR, many, sizeof many);
    dispatch_nvn(h, "nvnQueueSubmitCommands", QOBJ, 10, HARR, 0);
    assert(cmd_submits == 1);
    dispatch_nvn(h, "nvnQueueFlush", QOBJ, 0, 0, 0);
    assert(cmd_submits == 2);
    // Consecutive small submits coalesce in submission order and flush unlocked.
    memcpy(h->window + HARR, &h_guest, sizeof h_guest);
    dispatch_nvn(h, "nvnQueueSubmitCommands", QOBJ, 1, HARR, 0);
    memcpy(h->window + HARR, &h_host, sizeof h_host);
    dispatch_nvn(h, "nvnQueueSubmitCommands", QOBJ, 1, HARR, 0);
    assert(cmd_submits == 2);
    expected_handles[0] = (NVNcommandHandle)(uintptr_t)(h->window + STORAGE + 8192);
    expected_handles[1] = (NVNcommandHandle)(uintptr_t)host_seg_buf;
    expected_handle_n = 2;
    dispatch_nvn(h, "nvnQueueFlush", QOBJ, 0, 0, 0);
    assert(cmd_submits == 3);
    assert(h->bindings.diag.submits == 4 && h->bindings.diag.handles == 14);
    assert(h->bindings.diag.calls == 1 && h->bindings.diag.copies == 1);
    assert(h->bindings.diag.ends == 3);
    A32ListStats *stats = &h->bindings.diag.lists;
    assert(stats->reused == 1 && stats->unreferenced == 1 && stats->resubmits == 12);
    assert(stats->linked == 4 && stats->submitted_direct == 7 && !stats->missed);
    // A new generation of the host handle now contains two references
    // to the guest list with one draw each. No new direct draws.
    cmd_use_host_seg = 1;
    dispatch_nvn(h, "nvnCommandBufferEndRecording", CMD, 0, 0, 0);
    cmd_use_host_seg = 0;
    expected_handles[0] = expected_handles[1];
    expected_handle_n = 1;
    memcpy(h->window + HARR, &h_host, sizeof h_host);
    dispatch_nvn(h, "nvnQueueSubmitCommands", QOBJ, 1, HARR, 0);
    dispatch_nvn(h, "nvnQueueFlush", QOBJ, 0, 0, 0);
    assert(cmd_submits == 4);
    assert(stats->submitted_nested == 2 && stats->submitted_direct == 7);
    assert(stats->reused == 2 && stats->unreferenced == 1 && stats->resubmits == 12);
    // Shifted-offset arena re-init: reject overlap while recording, reclaim once idle.
    invoke("nvnCommandBufferBeginRecording", CMD, 0, 0, 1);
    invoke("nvnCommandBufferInitialize", CMD + 32, DEVICE, 0, -1);
    invoke("nvnCommandBufferEndRecording", CMD, 0, 0, 1);
    unsigned finis_before = cmd_finis;
    assert(invoke("nvnCommandBufferInitialize", CMD + 32, DEVICE, 0, 1) == 1);
    assert(cmd_finis == finis_before + 1 && h->bindings.cmd_count == 1);
    // LRU reclamation past 4096 idle command buffers preserves actively used buffers.
    enum { ARENA = HEAP + 524288 };
    for (unsigned i = 0; i < 4095; ++i)
        assert(invoke("nvnCommandBufferInitialize", ARENA + i * 256u, DEVICE, 0, 1) == 1);
    assert(h->bindings.cmd_count == 4096);
    assert(invoke("nvnCommandBufferIsRecording", CMD + 32, 0, 0, 1) == 0);
    assert(invoke("nvnCommandBufferInitialize", ARENA + 4095u * 256u, DEVICE, 0, 1) == 1);
    assert(h->bindings.cmd_count == 4096 && cmd_finis == finis_before + 2);
    invoke("nvnCommandBufferIsRecording", ARENA, 0, 0, -1);
    assert(invoke("nvnCommandBufferIsRecording", CMD + 32, 0, 0, 1) == 0);
    // Device cannot finalize while command buffer is live; ordered shutdown cleans up cleanly.
    invoke("nvnDeviceFinalize", DEVICE, 0, 0, -1);
    active = NULL;
    nxhost_arm32_close(h);
    assert(!live_cmd && !live_queue && !live && !live_dev && cmd_finis == finis_before + 2 + 4096);
    puts("PASS command buffer lifecycle, OOM callback trampoline, shifted overlap, LRU reclaim, hybrid handles and cleanup");
}

static NxArm32 *test_host(void) {
    NxArm32 *h = calloc(1, sizeof *h);
    assert(h && init_sync(h));
    h->sync_ready = 1;
    h->window = reserve_window();
    assert(h->window && !((uintptr_t)h->window & 0xffff));
    h->memory.window = h->window;
    h->memory.host_page = (uint32_t)sysconf(_SC_PAGESIZE);
    h->memory.pool = 2u << 20;
    active = &h->main_thread;
    active->host = h;
    h->bindings.window = h->window;
    h->bindings.map = map_graphics;
    assert(!memory_service(h, 1, (uint32_t[]){0,2u<<20,0,0}));
    invoke("nvnDeviceBuilderSetDefaults", DEV_BUILDER, 0, 0, 1);
    assert(invoke("nvnDeviceInitialize", DEVICE, DEV_BUILDER, 0, 1) && live_dev);
    BAD(BuilderSetDefaults, BUILDER+1, 0, 0);
    CALL(BuilderSetDefaults, BUILDER, 0, 0);
    CALL(BuilderSetDevice, BUILDER, DEVICE, 0);
    CALL(BuilderSetStorage, BUILDER, STORAGE, SIZE);
    CALL(BuilderSetFlags, BUILDER, 0x24, 0);
    return h;
}

// Neighbour scans read block - 1, block and block + 1: they must be three chains.
static void test_hash_buckets(void) {
    for (uint64_t k = 0; k < (1ull << 24); ++k) {
        uint32_t blk = (uint32_t)k;
        unsigned m = a32_hash_block(blk - 1), c = a32_hash_block(blk), p = a32_hash_block(blk + 1);
        assert(m != c && c != p && m != p && c < 8192);
    }
    assert(a32_hash_block(0x40000 >> 8) != a32_hash_block(0)); // the old 256 KiB alias
    puts("PASS spatial hash neighbours never share a chain");
}

// DM_A32_TRACE: the first N calls of each kind on a thread, then every 1024th, so a waiting loop shows without flooding the log
static void test_trace(void) {
    GuestThread t = {0};
    trace_level = 3;
    for (unsigned i = 1; i <= 2048; ++i) assert(trace_take(&t, A32_FORCE_FIRST + 1) == (i <= 3 || i % 1024 == 0));
    assert(trace_take(&t, A32_FORCE_FIRST + 2));   // another call counts apart
    trace_level = 0;
    assert(!trace_take(&t, A32_FORCE_FIRST + 3));
    assert(a32_forced_name(A32_FORCE_FIRST) && !a32_forced_name(A32_NVN_FIRST) && !a32_forced_name(A32_FORCE_FIRST + A32_FORCE_LIMIT - 1));
}

static void test_writer_span(void) {
    WriterSpan span = {0};
    WriterTotals totals = {0};
    writer_acquired(&span, 100, 110);
    writer_pause(&span, 130);
    // A callback runs from 130 to 510 while the writer is released.
    writer_acquired(&span, 510, 517);
    writer_pause(&span, 527);
    writer_record(&totals, &span, 4);
    assert(totals.calls == 1 && totals.acquisitions == 2);
    assert(totals.wait_ns == 17 && totals.hold_ns == 30 && totals.max_hold_ns == 30);
    assert(totals.retired_ns == 4);
    span = (WriterSpan){0};
    writer_acquired(&span, 600, 605);
    writer_pause(&span, 611);
    writer_record(&totals, &span, 2);
    assert(totals.calls == 2 && totals.acquisitions == 3);
    assert(totals.wait_ns == 22 && totals.hold_ns == 36 && totals.max_hold_ns == 30);
    assert(totals.retired_ns == 6);
    puts("PASS writer counts and hold time exclude callback gap and retired cleanup");
}

int main(int argc, char **argv) {
    if (argc < 2 || !strcmp(argv[1], "--cmds") || !strcmp(argv[1], "--pools")) test_hash_buckets();
    if (argc < 2 || !strcmp(argv[1], "--pools")) test_trace();
    NxArm32 *h = test_host();
    if (argc == 2 && !strcmp(argv[1], "--cmds")) {
        test_writer_span();
        test_cmds(h);
        test_syncs(test_host(), 1);
        test_cmd_lifecycle_contention(test_host());
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--syncs")) {
        test_syncs(h, 0);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--textures")) {
        test_textures(h);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--queues")) {
        test_queues(h);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--samplers")) {
        test_samplers(h);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--descriptors")) {
        test_descriptors(h);
        return 0;
    }
    memcpy(h->window+COPY, h->window+BUILDER, sizeof(NVNmemoryPoolBuilder));
    CALL(BuilderSetDefaults, BUILDER, 0, 0);
    assert(!CALL(BuilderGetMemory, BUILDER, 0, 0));
    assert(CALL(BuilderGetDevice, COPY, 0, 0) == DEVICE);
    assert(CALL(BuilderGetMemory, COPY, 0, 0) == STORAGE);
    assert(CALL(BuilderGetSize, COPY, 0, 0) == SIZE);
    assert(CALL(BuilderGetFlags, COPY, 0, 0) == 0x24);
    CALL(BuilderSetStorage, BUILDER, STORAGE, UINT32_MAX);
    BAD(Initialize, POOL, BUILDER, 0);
    CALL(BuilderSetStorage, BUILDER, HEAP+(2u<<20)-4096, SIZE);
    BAD(Initialize, POOL, BUILDER, 0);
    CALL(BuilderSetFlags, BUILDER, NVN_MEMORY_POOL_FLAGS_VIRTUAL, 0);
    BAD(Initialize, POOL, BUILDER, 0); // virtual pools require null storage
    fail_init = 1;
    assert(!CALL(Initialize, POOL, COPY, 0) && !h->bindings.pools);
    fail_init = 0;
    assert(CALL(Initialize, POOL, COPY, 0) && !rd(h->window+POOL));
    test_virtual_maps(h);
    BAD(Initialize, POOL, COPY, 0);
    assert(CALL(Map, POOL, 0, 0) == STORAGE);
    assert(CALL(GetBufferAddress, POOL, UINT32_MAX, 0) == STORAGE);
    bad_map = 1;
    BAD(Map, POOL, 0, 0);
    bad_map = 0;
    assert(CALL(GetSize, POOL, 0, 0) == SIZE && CALL(GetFlags, POOL, 0, 0) == 0x24);
    CALL(FlushMappedRange, POOL, SIZE-16, 16);
    CALL(InvalidateMappedRange, POOL, SIZE-16, 16);
    BAD(FlushMappedRange, POOL, SIZE-16, 17);
    BAD(InvalidateMappedRange, POOL, UINT32_MAX, 1);
    assert(ranges == 2);
    assert(memory_service(h, 1, (uint32_t[]){0,0,0,0}) == BAD_STATE);
    assert(memory_service(h, 2, (uint32_t[]){STORAGE,SIZE,1,0}) == BAD_STATE);
    assert(memory_service(h, 4, (uint32_t[]){ARM32_STACK_START,STORAGE,SIZE,0}) == BAD_STATE);
    uint32_t handle;
    assert(create_transfer(h, STORAGE, SIZE, 0, &handle) == BAD_STATE);
    CALL(Finalize, POOL, 0, 0);
    BAD(Map, POOL, 0, 0);
    assert(!a32_pool_overlaps(&h->bindings, STORAGE, SIZE));
    assert(CALL(Initialize, POOL, COPY, 0));
    // Cross-thread stack visibility: a worker can synchronize on main_thread's stack.
    h->main_thread.stack_top = ARM32_STACK_START + BLOCK + STACK;
    h->main_thread.stack_bytes = STACK;
    h->workers[0].state = STARTED;
    h->workers[0].thread.host = h;
    h->workers[0].thread.stack_top = ARM32_STACK_START + 3 * BLOCK + 2 * STACK;
    h->workers[0].thread.stack_bytes = STACK;
    h->workers[0].thread.tls = ARM32_TLS_START + BLOCK;
    active = &h->workers[0].thread;
    assert(guest_bytes(h, h->main_thread.stack_top - 64, 4, 1));
    assert(!guest_bytes(h, ARM32_TLS_START, 4, 1)); // other thread's TLS stays private
    active = &h->main_thread;
    h->workers[0] = (Worker){0};
    h->main_thread.stack_top = 0;
    h->main_thread.stack_bytes = 0;
    active = NULL;
    nxhost_arm32_close(h);
    assert(created == 2 && finalized == 2 && !live);
    puts("PASS copied builders, pool lifetime, pointer translation, range and mapping guards, cleanup");
}
