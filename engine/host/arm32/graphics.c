// ARM32 NVN discovery follows nxnative's custom_nvnBootstrapLoader and
// custom_nvnDeviceGetProcAddress (LICENSE-nxnative). PN resolves each name.
// The guest sees a trampoline, never a truncated native function pointer.
#include "bridges.h"
#define DM_ARM32_IMPL
#include "arm32.h"
#include "../../gfx/nvn/nvn_protos.h"
#include "../../gfx/nvn/nvn_obj.h"
#include "../../gfx/nvn/dirty_scan_stats.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static pthread_mutex_t g_handle_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_diag_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_cmd_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_lru_mu = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local const char *a32_tls_last_nvn;
const char *a32_last_nvn_name(void) { return a32_tls_last_nvn ? a32_tls_last_nvn : "none"; }

#define A32_NVN(name) SLOT_##name,
enum {
#include "a32_nvn.inc"
    SLOT_COUNT
};
#undef A32_NVN
#define A32_NVN(name) #name,
static const char *const names[] = {
#include "a32_nvn.inc"
};
#undef A32_NVN

_Static_assert((unsigned)SLOT_COUNT <= A32_NVN_LIMIT &&
               A32_NVN_FIRST + SLOT_COUNT <= ARM32_HLE_MAX_SLOTS, "NVN slot limit");
_Static_assert(A32_FORCE_FIRST + A32_FORCE_LIMIT <= A32_NVN_FIRST, "NVN slot overlap");

static void *object(A32Bindings *b, uint32_t addr, uint32_t n, unsigned alignment, int write) {
    if (!addr || addr % alignment || !b->map) return NULL;
    return b->map(addr, n, write);
}

static int stack_u32(A32Bindings *b, const uint32_t *r, uint32_t off, uint32_t *out) {
    if (!r[13] || r[13] > UINT32_MAX - off) return 0;
    const void *p = object(b, r[13] + off, 4, 4, 0);
    if (!p) return 0;
    *out = rd(p);
    return 1;
}

static int stack_u64(A32Bindings *b, const uint32_t *r, uint32_t off, uint64_t *out) {
    uint32_t lo = 0, hi = 0;
    if (!stack_u32(b, r, off, &lo) || !stack_u32(b, r, off + 4, &hi)) return 0;
    *out = (uint64_t)lo | ((uint64_t)hi << 32);
    return 1;
}

typedef struct A32Device {
    struct A32Device *next;
    uint32_t addr;
    unsigned children;
    NVNT_nvnDeviceFinalize finish;
    _Alignas(16) NVNdevice native;
} A32Device;

static A32Device *find_device(A32Bindings *b, uint32_t addr) {
    if (!addr) return NULL;
    for (A32Device *d = b->devices; d; d = d->next)
        if (d->addr == addr) return d;
    return NULL;
}

// Copy once and compare only to the build's NVN names. Caller owns the
// instance lock. No guest memory or arbitrary strings go to the resolver.
static int resolve(A32Bindings *b, void *fn, uint32_t *r, int bootstrap) {
    uint32_t addr = r[bootstrap ? 0 : 1];
    if (!addr) { r[0] = 0; return 1; }
    char key[96];
    for (unsigned i = 0; ; ++i) {
        if (i == sizeof key || addr > UINT32_MAX - i) return -1;
        const char *byte = object(b, addr + i, 1, 1, 0);
        if (!byte) return -1;
        key[i] = *byte;
        if (!key[i]) break;
    }
    unsigned id = 0;
    while (id < SLOT_COUNT && strcmp(key, names[id])) ++id;
    if (id == SLOT_COUNT) {
        if (b->missing_nvn_logs++ < 16)
            fprintf(stderr, "[a32] NVN missing %s (in_table=0)\n", key);
        r[0] = 0;
        return 1;
    }
    if (!b->nvn[id]) {
        void *target;
        if (bootstrap) {
            target = ((void *(*)(const char *))fn)(names[id]);
        } else {
            NVNdevice *d = NULL;
            if (r[0]) {
                A32Device *dev = find_device(b, r[0]);
                if (!dev) return -1;
                d = &dev->native;
            }
            target = (void *)((NVNT_nvnDeviceGetProcAddress)fn)(d, names[id]);
        }
        if (!target) {
            if (b->missing_nvn_logs++ < 16)
                fprintf(stderr, "[a32] NVN missing %s (in_table=1)\n", key);
            r[0] = 0;
            return 1;
        }
        b->nvn[id] = target;
        if (bootstrap || id == SLOT_nvnDeviceGetInteger ||
            id == SLOT_nvnCommandBufferCallCommands || id == SLOT_nvnCommandBufferCopyCommands ||
            id == SLOT_nvnCommandBufferGetCommandMemoryUsed || id == SLOT_nvnCommandBufferGetControlMemoryUsed ||
            id == SLOT_nvnCommandBufferAddControlMemory || id == SLOT_nvnQueueSubmitCommands)
            fprintf(stderr, "[a32] NVN resolved %s\n", names[id]);
    }
    r[0] = ARM32_HLE_BASE + 4u * (A32_NVN_FIRST + id);
    return 1;
}

int a32_boot_nvn(A32Bindings *b, void *fn, uint32_t *r) {
    b->nvn_loader = (void *(*)(const char *))fn;
    return resolve(b, fn, r, 1);
}

// Builder copies must survive reuse of a stack address. Store only
// guest words in the opaque object and rebuild PN's builder on demand.
typedef struct { uint32_t device, storage, bytes, flags; } PoolSpec;
_Static_assert(sizeof(PoolSpec) <= sizeof(NVNmemoryPoolBuilder), "pool builder size");

typedef struct A32Pool {
    struct A32Pool *next, *hash_next, *virt_next;
    A32Device *device;
    uint32_t addr, storage, bytes;
    uint8_t *host_base;
    int is_virtual, vaddr_used;
    uint64_t vgpu_base, token;
    unsigned children, desc_children;
    NVNT_nvnMemoryPoolFinalize finish;
    _Alignas(16) NVNmemoryPool native;
} A32Pool;
_Static_assert(sizeof(NVNmemoryPool) <= 256, "pool spatial bucket stride");

typedef struct A32Queue {
    struct A32Queue *next;
    A32Device *device;
    uint32_t addr, mem, mem_sz;
    unsigned busy;
    pthread_mutex_t submit_mu;
    pthread_cond_t submit_turn;
    uint64_t issued, completed;
    NVNcommandHandle *pending;
    uint32_t pending_count, pending_cap;
    NVNT_nvnQueueSubmitCommands submit_fn;
    NVNT_nvnQueueFinalize finish;
    _Alignas(16) NVNqueue native;
} A32Queue;

enum {
    A32_MAGIC_TEX = 0x54455833u,
    A32_MAGIC_PRG = 0x50524733u,
    A32_MAGIC_SYN = 0x53594e33u,
    A32_MAGIC_BUF = 0x42554633u,
    A32_MAGIC_EV  = 0x45564e33u
};

typedef struct {
    uint32_t magic, reserved;
    uint64_t token;
} A32ObjStamp;

// Guest-safe POD snapshot written into NVNtexture so value copies survive
// finalization of another copy while the backing NVNmemoryPool stays live.
typedef struct {
    A32ObjStamp stamp;
    uint64_t pool_token;
    uint32_t device, pool, off, gl_name;
    nvn_texdesc d;
    uint8_t has_layout, layout[8];
    uint8_t set_swz, stencil;
    uint16_t swz;
} GuestTexture;
_Static_assert(offsetof(GuestTexture, stamp) == 0, "guest texture stamp offset");
_Static_assert(sizeof(GuestTexture) <= 0x80, "guest texture fits smallest NVNtexture");

static struct A32Texture *rematerialize_texture(A32Bindings *b, uint32_t addr, uint64_t tok);

static void stamp_guest(A32Bindings *b, uint32_t addr, uint32_t magic, uint64_t token) {
    void *dst = object(b, addr, sizeof(A32ObjStamp), 4, 1);
    if (!dst) return;
    A32ObjStamp s = {magic, 0, token};
    memcpy(dst, &s, sizeof s);
}

static int read_stamp_full(A32Bindings *b, uint32_t addr, uint32_t magic, uint64_t *token) {
    const void *src = object(b, addr, sizeof(A32ObjStamp), 4, 0);
    if (!src) return 0;
    A32ObjStamp s;
    memcpy(&s, src, sizeof s);
    if (s.magic != magic) return 0;
    *token = s.token;
    return 1;
}

static uint64_t read_stamp(A32Bindings *b, uint32_t addr, uint32_t magic) {
    uint64_t tok = 0;
    return read_stamp_full(b, addr, magic, &tok) ? tok : 0;
}

enum { A32_HASH_BITS = 13, A32_HASH_BUCKETS = 1u << A32_HASH_BITS };

// Fibonacci hash of a 256-byte block index. The old (addr >> 8) & 1023 put
// addresses 256 KiB apart into one chain. Neighbour scans visit block - 1,
// block and block + 1: multiplying by this odd constant moves the top bits
// by 5062-5063 (+-1) or 1933-1934 (+-2) buckets, so they never share a chain.
static inline unsigned block_bucket(uint32_t block) {
    return (block * 0x9E3779B1u) >> (32 - A32_HASH_BITS);
}

static inline unsigned addr_bucket(uint32_t addr) {
    return block_bucket(addr >> 8);
}

unsigned a32_hash_block(uint32_t block) { return block_bucket(block); }

static inline unsigned tok_hash(uint64_t tok) { return (unsigned)(tok ^ (tok >> 10)); }
static inline unsigned tok_bucket(uint64_t tok) { return tok_hash(tok) & (A32_HASH_BUCKETS - 1); }
// The buffer token table grows with the buffers (buf_tok_grow): a game can keep tens of thousands live
// (Pikmin 3 Deluxe: 65,536 in play), and a fixed table makes every buffer call walk a long chain.
static inline unsigned buf_tok_bucket(const A32Bindings *b, uint64_t tok) { return tok_hash(tok) & b->buf_tok_mask; }

typedef struct A32Texture {
    struct A32Texture *next, *prev, *addr_next, *tok_next;
    A32Device *device;
    A32Pool *pool;
    uint32_t addr, off;
    uint64_t token;
    unsigned windows;
    NVNT_nvnTextureFinalize finish;
    _Alignas(16) NVNtexture native;
} A32Texture;

typedef struct A32Window {
    struct A32Window *next;
    A32Device *device;
    A32Texture *tex[4];
    int32_t ntex;
    uint32_t addr, native_token;
    unsigned busy;
    NVNT_nvnWindowFinalize finish;
    _Alignas(16) NVNwindow native;
} A32Window;

typedef struct A32Sync {
    struct A32Sync *next;
    A32Device *device;
    uint32_t addr;
    uint64_t token;
    unsigned busy;
    NVNT_nvnSyncFinalize finish;
    _Alignas(16) NVNsync native;
} A32Sync;
_Static_assert(sizeof(NVNsync) == sizeof(((A32WaitOp *)0)->sync_snap), "NVNsync wait snapshot size");

typedef struct A32Buffer {
    struct A32Buffer *next, *prev, *addr_next, *tok_next;
    A32Device *device;
    A32Pool *pool;
    uint32_t addr, off, size;
    uint64_t token;
    NVNT_nvnBufferFinalize finish;
    _Alignas(16) NVNbuffer native;
} A32Buffer;
_Static_assert(sizeof(NVNbuffer) <= 256, "buffer spatial bucket stride");

typedef struct A32Event {
    struct A32Event *next;
    A32Pool *pool;
    uint32_t addr;
    int64_t off;
    uint64_t token;
    NVNT_nvnEventFinalize finish;
    _Alignas(16) NVNevent native;
} A32Event;

typedef struct A32CmdBuf {
    struct A32CmdBuf *next, *prev, *hash_next, *retired_next;
    A32Bindings *bindings;
    A32Device *device;
    uint32_t addr;
    uint32_t cb_guest, cb_data_guest;
    uint32_t ctl_guest, ctl_size, ctl_used;
    unsigned pins;
    int in_lru;
    uint8_t guest_cb_snap[32], guest_ctl_snap[32];
    uint8_t has_cb_snap, has_ctl_snap;
    A32ListCounts diag;
    NVNT_nvnCommandBufferFinalize finish;
    _Alignas(16) NVNcommandBuffer native;
} A32CmdBuf;
_Static_assert(sizeof(NVNcommandBuffer) <= 256, "cmdbuf spatial bucket stride");

typedef struct A32Program {
    struct A32Program *next;
    struct A32Program *hash_next;
    A32Device *device;
    uint32_t addr;
    uint64_t token;
    NVNT_nvnProgramFinalize finish;
    _Alignas(16) NVNprogram native;
} A32Program;
_Static_assert(sizeof(prog_t) <= 256, "program spatial bucket stride");

static unsigned prog_bucket(uint32_t addr) {
    return addr_bucket(addr);
}

static A32Program *find_program(A32Bindings *b, uint32_t addr) {
    if (!addr) return NULL;
    if (b->program_buckets) {
        for (A32Program *p = b->program_buckets[prog_bucket(addr)]; p; p = p->hash_next)
            if (p->addr == addr) return p;
    }
    uint64_t tok = read_stamp(b, addr, A32_MAGIC_PRG);
    if (tok) {
        for (A32Program *p = b->programs; p; p = p->next)
            if (p->token == tok) return p;
    }
    return NULL;
}

static uint64_t lookup_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static A32Pool *find_pool(A32Bindings *b, uint32_t addr) {
    if (!addr) return NULL;
    uint64_t start = b->diag_presents < A32_DIAG_LIMIT ? lookup_ns() : 0;
    A32Pool *p = NULL;
    if (b->pool_buckets) {
        for (p = b->pool_buckets[addr_bucket(addr)]; p && p->addr != addr; p = p->hash_next) {}
    } else {
        for (p = b->pools; p && p->addr != addr; p = p->next) {}
    }
    if (start) {
        __atomic_fetch_add(&b->diag.find_ns, lookup_ns() - start, __ATOMIC_RELAXED);
        __atomic_fetch_add(&b->diag.finds, 1u, __ATOMIC_RELAXED);
    }
    return p;
}

static A32Texture *find_texture_by_token(A32Bindings *b, uint64_t tok) {
    if (!tok) return NULL;
    if (b->tex_tok_buckets) {
        for (A32Texture *t = b->tex_tok_buckets[tok_bucket(tok)]; t; t = t->tok_next)
            if (t->token == tok) return t;
        return NULL;
    }
    for (A32Texture *t = b->textures; t; t = t->next)
        if (t->token == tok) return t;
    return NULL;
}

static A32Texture *find_texture_by_addr(A32Bindings *b, uint32_t addr) {
    if (!addr) return NULL;
    if (b->tex_addr_buckets) {
        for (A32Texture *t = b->tex_addr_buckets[addr_bucket(addr)]; t; t = t->addr_next)
            if (t->addr == addr) return t;
        return NULL;
    }
    for (A32Texture *t = b->textures; t; t = t->next)
        if (t->addr == addr) return t;
    return NULL;
}

static A32Texture *find_texture(A32Bindings *b, uint32_t addr, A32WaitOp *wait) {
    if (!addr) return NULL;
    uint64_t tok = 0;
    if (read_stamp_full(b, addr, A32_MAGIC_TEX, &tok)) {
        if (!tok) return NULL;
        A32Texture *t = find_texture_by_token(b, tok);
        if (t) return t;
        // Only a writer may recreate the host object and publish its token.
        // The caller must bail out before changing registers or recording.
        if (wait && wait->read_only) {
            wait->retry_writer = 1;
            return NULL;
        }
        return rematerialize_texture(b, addr, tok);
    }
    return find_texture_by_addr(b, addr);
}

static A32Window *find_window(A32Bindings *b, uint32_t addr) {
    if (!addr) return NULL;
    for (A32Window *w = b->windows; w; w = w->next)
        if (w->addr == addr) return w;
    return NULL;
}

static A32Sync *find_sync(A32Bindings *b, uint32_t addr) {
    if (!addr) return NULL;
    for (A32Sync *s = b->syncs; s; s = s->next)
        if (s->addr == addr) return s;
    uint64_t tok = read_stamp(b, addr, A32_MAGIC_SYN);
    if (tok) {
        for (A32Sync *s = b->syncs; s; s = s->next)
            if (s->token == tok) return s;
    }
    return NULL;
}

static A32Buffer *find_buffer_by_token(A32Bindings *b, uint64_t tok) {
    if (!tok) return NULL;
    if (b->buf_tok_buckets) {
        for (A32Buffer *buf = b->buf_tok_buckets[buf_tok_bucket(b, tok)]; buf; buf = buf->tok_next)
            if (buf->token == tok) return buf;
        return NULL;
    }
    for (A32Buffer *buf = b->buffers; buf; buf = buf->next)
        if (buf->token == tok) return buf;
    return NULL;
}

static A32Buffer *find_buffer_by_addr(A32Bindings *b, uint32_t addr) {
    if (!addr) return NULL;
    if (b->buf_addr_buckets) {
        for (A32Buffer *buf = b->buf_addr_buckets[addr_bucket(addr)]; buf; buf = buf->addr_next)
            if (buf->addr == addr) return buf;
        return NULL;
    }
    for (A32Buffer *buf = b->buffers; buf; buf = buf->next)
        if (buf->addr == addr) return buf;
    return NULL;
}

static A32Buffer *find_buffer(A32Bindings *b, uint32_t addr) {
    if (!addr) return NULL;
    uint64_t tok = 0;
    if (read_stamp_full(b, addr, A32_MAGIC_BUF, &tok))
        return tok ? find_buffer_by_token(b, tok) : NULL;
    return find_buffer_by_addr(b, addr);
}

static A32Event *find_event(A32Bindings *b, uint32_t addr) {
    if (!addr) return NULL;
    for (A32Event *e = b->events; e; e = e->next)
        if (e->addr == addr) return e;
    return NULL;
}

int a32_pool_overlaps(const A32Bindings *b, uint32_t addr, uint32_t bytes) {
    for (const A32Pool *p = b->pools; p; p = p->next)
        if (!p->is_virtual && overlaps(p->storage, p->bytes, addr, bytes)) return 1;
    return 0;
}

static void release_device(A32Bindings *b, A32Device **link) {
    A32Device *d = *link;
    *link = d->next;
    --b->device_count;
    d->finish(&d->native);
    free(d);
}

static void release_pool(A32Bindings *b, A32Pool **link) {
    A32Pool *p = *link;
    *link = p->next;
    if (b->pool_buckets) {
        A32Pool **h = &b->pool_buckets[addr_bucket(p->addr)];
        while (*h && *h != p) h = &(*h)->hash_next;
        if (*h) *h = p->hash_next;
    }
    if (p->is_virtual) {
        A32Pool **vp = &b->virtual_pools;
        while (*vp && *vp != p) vp = &(*vp)->virt_next;
        if (*vp) *vp = p->virt_next;
    } else if (b->reg_pools) {
        for (unsigned i = 0; i < b->reg_pool_count; ++i) {
            if (b->reg_pools[i].storage == p->storage &&
                b->reg_pools[i].bytes == p->bytes &&
                b->reg_pools[i].host_base == p->host_base) {
                memmove(&b->reg_pools[i], &b->reg_pools[i + 1],
                        (b->reg_pool_count - 1u - i) * sizeof *b->reg_pools);
                --b->reg_pool_count;
                break;
            }
        }
    }
    if (p->device) --p->device->children;
    --b->pool_count;
    p->finish(&p->native);
    free(p);
}

static void release_queue(A32Bindings *b, A32Queue **link) {
    A32Queue *q = *link;
    *link = q->next;
    pthread_cond_destroy(&q->submit_turn);
    pthread_mutex_destroy(&q->submit_mu);
    free(q->pending);
    if (q->device) --q->device->children;
    --b->queue_count;
    q->finish(&q->native);
    free(q);
}

static void tex_detach_addr(A32Bindings *b, A32Texture *t) {
    if (!t->addr) return;
    if (b->tex_addr_buckets) {
        A32Texture **h = &b->tex_addr_buckets[addr_bucket(t->addr)];
        while (*h && *h != t) h = &(*h)->addr_next;
        if (*h) *h = t->addr_next;
        t->addr_next = NULL;
    }
    t->addr = 0;
}

static int tex_insert(A32Bindings *b, A32Texture *t) {
    if (!b->tex_addr_buckets) {
        b->tex_addr_buckets = calloc(A32_HASH_BUCKETS, sizeof *b->tex_addr_buckets);
        if (!b->tex_addr_buckets) return 0;
    }
    if (!b->tex_tok_buckets) {
        b->tex_tok_buckets = calloc(A32_HASH_BUCKETS, sizeof *b->tex_tok_buckets);
        if (!b->tex_tok_buckets) return 0;
    }
    t->prev = NULL;
    t->next = b->textures;
    if (b->textures) b->textures->prev = t;
    b->textures = t;
    if (t->addr) {
        unsigned bk = addr_bucket(t->addr);
        t->addr_next = b->tex_addr_buckets[bk];
        b->tex_addr_buckets[bk] = t;
    }
    if (t->token) {
        unsigned bk = tok_bucket(t->token);
        t->tok_next = b->tex_tok_buckets[bk];
        b->tex_tok_buckets[bk] = t;
    }
    return 1;
}

static void release_texture_ptr(A32Bindings *b, A32Texture *t) {
    if (t->prev) t->prev->next = t->next;
    else b->textures = t->next;
    if (t->next) t->next->prev = t->prev;
    tex_detach_addr(b, t);
    if (t->token && b->tex_tok_buckets) {
        A32Texture **h = &b->tex_tok_buckets[tok_bucket(t->token)];
        while (*h && *h != t) h = &(*h)->tok_next;
        if (*h) *h = t->tok_next;
    }
    if (t->pool) --t->pool->children;
    if (t->device) --t->device->children;
    --b->texture_count;
    t->finish(&t->native);
    free(t);
}

static void release_texture(A32Bindings *b, A32Texture **link) {
    release_texture_ptr(b, *link);
}

static void release_window(A32Bindings *b, A32Window **link) {
    A32Window *w = *link;
    *link = w->next;
    for (int i = 0; i < w->ntex; ++i)
        if (w->tex[i]) --w->tex[i]->windows;
    if (w->device) --w->device->children;
    --b->window_count;
    w->finish(&w->native);
    free(w);
}

static void release_sync(A32Bindings *b, A32Sync **link) {
    A32Sync *s = *link;
    *link = s->next;
    if (s->device) --s->device->children;
    --b->sync_count;
    s->finish(&s->native);
    free(s);
}

enum { BUF_EV_INIT = 1, BUF_EV_RELEASE, BUF_EV_DETACH, BUF_EV_INIT_FAIL };
static void note_buf_event(uint32_t addr, unsigned kind, uint64_t token);
static void detach_reused_objects(A32Bindings *b, uint32_t addr, uint32_t size);
static void buf_detach_addr(A32Bindings *b, A32Buffer *buf) {
    if (!buf->addr) return;
    note_buf_event(buf->addr, BUF_EV_DETACH, buf->token);
    if (b->buf_addr_buckets) {
        A32Buffer **h = &b->buf_addr_buckets[addr_bucket(buf->addr)];
        while (*h && *h != buf) h = &(*h)->addr_next;
        if (*h) *h = buf->addr_next;
        buf->addr_next = NULL;
    }
    buf->addr = 0;
}

// Up to one buffer record a bucket: at more, the table doubles (to at most A32_BUF_TOK_MAX buckets) and every
// record moves to its new bucket. A table that cannot grow stays as it is: lookups are slower, not wrong.
enum { A32_BUF_TOK_MAX = 1u << 20 };
static void buf_tok_grow(A32Bindings *b) {
    unsigned n = b->buf_tok_mask + 1;
    if (b->buffer_count < n || n >= A32_BUF_TOK_MAX) return;
    A32Buffer **t = calloc((size_t)n * 2, sizeof *t);
    if (!t) return;
    b->buf_tok_mask = n * 2 - 1;
    for (A32Buffer *x = b->buffers; x; x = x->next) {
        if (!x->token) continue;
        unsigned bk = buf_tok_bucket(b, x->token);
        x->tok_next = t[bk];
        t[bk] = x;
    }
    free(b->buf_tok_buckets);
    b->buf_tok_buckets = t;
}

static int buf_insert(A32Bindings *b, A32Buffer *buf) {
    if (!b->buf_addr_buckets) {
        b->buf_addr_buckets = calloc(A32_HASH_BUCKETS, sizeof *b->buf_addr_buckets);
        if (!b->buf_addr_buckets) return 0;
    }
    if (!b->buf_tok_buckets) {
        b->buf_tok_buckets = calloc(A32_HASH_BUCKETS, sizeof *b->buf_tok_buckets);
        if (!b->buf_tok_buckets) return 0;
        b->buf_tok_mask = A32_HASH_BUCKETS - 1;
    }
    buf_tok_grow(b);   // before buf joins the list: the move covers the records already there
    buf->prev = NULL;
    buf->next = b->buffers;
    if (b->buffers) b->buffers->prev = buf;
    b->buffers = buf;
    if (buf->addr) {
        unsigned bk = addr_bucket(buf->addr);
        buf->addr_next = b->buf_addr_buckets[bk];
        b->buf_addr_buckets[bk] = buf;
    }
    if (buf->token) {
        unsigned bk = buf_tok_bucket(b, buf->token);
        buf->tok_next = b->buf_tok_buckets[bk];
        b->buf_tok_buckets[bk] = buf;
    }
    return 1;
}

// Diagnostic (6W.4): the last 256 buffer events, shown for an address the host does not know.
static struct { uint32_t addr, kind; uint64_t token; } buf_events[256];
static unsigned buf_event_next;
static void note_buf_event(uint32_t addr, unsigned kind, uint64_t token) {
    unsigned i = __atomic_fetch_add(&buf_event_next, 1, __ATOMIC_RELAXED) & 255;
    buf_events[i].addr = addr; buf_events[i].kind = kind; buf_events[i].token = token;
}
static void show_buf_events(uint32_t addr) {
    static const char *kinds[] = {"?", "initialized", "released", "address detached", "init failed"};
    unsigned end = __atomic_load_n(&buf_event_next, __ATOMIC_RELAXED), shown = 0;
    for (unsigned k = end > 256 ? end - 256 : 0; k < end; ++k) {
        unsigned i = k & 255;
        if (!overlaps(buf_events[i].addr, 48, addr, 48)) continue;
        fprintf(stderr, "[a32]   buffer event %u ago: 0x%x %s (token %llu)\n", end - k,
                buf_events[i].addr, kinds[buf_events[i].kind < 5 ? buf_events[i].kind : 0],
                (unsigned long long)buf_events[i].token);
        ++shown;
    }
    fprintf(stderr, "[a32]   %u of the last %u buffer events touch 0x%x\n", shown, end < 256 ? end : 256, addr);
}

static void release_buffer_ptr(A32Bindings *b, A32Buffer *buf) {
    note_buf_event(buf->addr, BUF_EV_RELEASE, buf->token);
    if (buf->prev) buf->prev->next = buf->next;
    else b->buffers = buf->next;
    if (buf->next) buf->next->prev = buf->prev;
    buf_detach_addr(b, buf);
    if (buf->token && b->buf_tok_buckets) {
        A32Buffer **h = &b->buf_tok_buckets[buf_tok_bucket(b, buf->token)];
        while (*h && *h != buf) h = &(*h)->tok_next;
        if (*h) *h = buf->tok_next;
    }
    if (buf->pool) --buf->pool->children;
    if (buf->device) --buf->device->children;
    --b->buffer_count;
    buf->finish(&buf->native);
    free(buf);
}

static void release_buffer(A32Bindings *b, A32Buffer **link) {
    release_buffer_ptr(b, *link);
}

static void release_event(A32Bindings *b, A32Event **link) {
    A32Event *ev = *link;
    *link = ev->next;
    if (ev->pool) --ev->pool->children;
    --b->event_count;
    ev->finish(&ev->native);
    free(ev);
}

// Publish hash links with release ordering while LRU links stay under g_lru_mu.
static int cmd_insert(A32Bindings *b, A32CmdBuf *cmd) {
    A32CmdBuf **buckets = __atomic_load_n(&b->cmd_buckets, __ATOMIC_RELAXED);
    if (!buckets) {
        buckets = calloc(A32_HASH_BUCKETS, sizeof *buckets);
        if (!buckets) return 0;
        __atomic_store_n(&b->cmd_buckets, buckets, __ATOMIC_RELEASE);
    }
    pthread_mutex_lock(&g_lru_mu);
    cmd->prev = NULL;
    cmd->next = b->cmds;
    if (b->cmds) b->cmds->prev = cmd;
    else b->cmds_tail = cmd;
    b->cmds = cmd;
    cmd->in_lru = 1;
    pthread_mutex_unlock(&g_lru_mu);
    unsigned bk = addr_bucket(cmd->addr);
    cmd->hash_next = buckets[bk];
    __atomic_store_n(&buckets[bk], cmd, __ATOMIC_RELEASE);
    return 1;
}

static void cmd_touch(A32Bindings *b, A32CmdBuf *cmd) {
    if (!cmd->in_lru || cmd == b->cmds) return;
    if (cmd->prev) cmd->prev->next = cmd->next;
    if (cmd->next) cmd->next->prev = cmd->prev;
    else b->cmds_tail = cmd->prev;
    cmd->prev = NULL;
    cmd->next = b->cmds;
    if (b->cmds) b->cmds->prev = cmd;
    else b->cmds_tail = cmd;
    b->cmds = cmd;
}

static void release_cmd_ptr(A32Bindings *b, A32CmdBuf *cmd, int defer) {
    pthread_mutex_lock(&g_lru_mu);
    if (cmd->in_lru) {
        if (cmd->prev) cmd->prev->next = cmd->next;
        else b->cmds = cmd->next;
        if (cmd->next) cmd->next->prev = cmd->prev;
        else b->cmds_tail = cmd->prev;
        cmd->prev = cmd->next = NULL;
        cmd->in_lru = 0;
    }
    pthread_mutex_unlock(&g_lru_mu);
    A32CmdBuf **buckets = __atomic_load_n(&b->cmd_buckets, __ATOMIC_RELAXED);
    if (buckets) {
        A32CmdBuf **h = &buckets[addr_bucket(cmd->addr)];
        while (*h && *h != cmd) h = &(*h)->hash_next;
        if (*h) __atomic_store_n(h, cmd->hash_next, __ATOMIC_RELEASE);
    }
    if (cmd->device) __atomic_fetch_sub(&cmd->device->children, 1u, __ATOMIC_RELAXED);
    __atomic_fetch_sub(&b->cmd_count, 1u, __ATOMIC_RELAXED);
    cmd->finish(&cmd->native);
    if (defer || __atomic_load_n(&cmd->pins, __ATOMIC_ACQUIRE)) {
        if (!defer && b->diag_presents < A32_DIAG_LIMIT)
            __atomic_fetch_add(&b->diag.cmd_pin_skips, 1u, __ATOMIC_RELAXED);
        cmd->retired_next = b->retired_cmds;
        b->retired_cmds = cmd;
        __atomic_fetch_add(&b->retired_cmd_count, 1u, __ATOMIC_RELAXED);
        if (b->diag_presents < A32_DIAG_LIMIT)
            __atomic_fetch_add(&b->diag.cmd_retired, 1u, __ATOMIC_RELAXED);
        return;
    }
    free(cmd);
    if (b->diag_presents < A32_DIAG_LIMIT)
        __atomic_fetch_add(&b->diag.cmd_freed, 1u, __ATOMIC_RELAXED);
}

static void release_cmd(A32Bindings *b, A32CmdBuf **link) {
    release_cmd_ptr(b, *link, 0);
}

void a32_drain_retired_cmds(A32Bindings *b) {
    if (!__atomic_load_n(&b->retired_cmd_count, __ATOMIC_RELAXED)) return;
    A32CmdBuf **link = &b->retired_cmds;
    while (*link) {
        A32CmdBuf *c = *link;
        if (__atomic_load_n(&c->pins, __ATOMIC_ACQUIRE)) {
            if (b->diag_presents < A32_DIAG_LIMIT)
                __atomic_fetch_add(&b->diag.cmd_pin_skips, 1u, __ATOMIC_RELAXED);
            link = &c->retired_next;
            continue;
        }
        *link = c->retired_next;
        __atomic_fetch_sub(&b->retired_cmd_count, 1u, __ATOMIC_RELAXED);
        free(c);
        if (b->diag_presents < A32_DIAG_LIMIT)
            __atomic_fetch_add(&b->diag.cmd_freed, 1u, __ATOMIC_RELAXED);
    }
}

static void release_program(A32Bindings *b, A32Program **link) {
    A32Program *p = *link;
    *link = p->next;
    if (p->addr && b->program_buckets) {
        A32Program **h = &b->program_buckets[prog_bucket(p->addr)];
        while (*h && *h != p) h = &(*h)->hash_next;
        if (*h) *h = p->hash_next;
    }
    if (p->device) --p->device->children;
    --b->program_count;
    p->finish(&p->native);
    free(p);
}

// Nintendo's agl/nn::gfx often initializes value-copyable NVN objects on the stack,
// copies their bytes to the heap, and reuses the stack frame without finalizing the
// stack temporary. Detach stale stack addresses while keeping their tokens alive.
static void detach_stack_overlaps(A32Bindings *b, uint32_t addr, uint32_t size) {
    if (addr < ARM32_STACK_START || addr >= ARM32_STACK_START + ARM32_STACK_SIZE) return;
    uint32_t tsz = b->sdk_major && b->sdk_major <= 10 ? 0xC0 : 0x80;
    if (b->tex_addr_buckets && size <= 256) {
        uint32_t base = addr >> 8;
        for (int d = -1; d <= 1; ++d) {
            for (A32Texture *t = b->tex_addr_buckets[block_bucket(base + (uint32_t)d)]; t; ) {
                A32Texture *next = t->addr_next;
                if (overlaps(t->addr, tsz, addr, size)) tex_detach_addr(b, t);
                t = next;
            }
        }
    } else {
        for (A32Texture *t = b->textures; t; t = t->next)
            if (t->addr && overlaps(t->addr, tsz, addr, size)) tex_detach_addr(b, t);
    }
    for (A32Sync *s = b->syncs; s; s = s->next)
        if (s->addr && overlaps(s->addr, sizeof s->native, addr, size)) s->addr = 0;
    if (b->buf_addr_buckets && size <= 256) {
        uint32_t base = addr >> 8;
        for (int d = -1; d <= 1; ++d) {
            for (A32Buffer *buf = b->buf_addr_buckets[block_bucket(base + (uint32_t)d)]; buf; ) {
                A32Buffer *next = buf->addr_next;
                if (overlaps(buf->addr, sizeof buf->native, addr, size)) buf_detach_addr(b, buf);
                buf = next;
            }
        }
    } else {
        for (A32Buffer *buf = b->buffers; buf; buf = buf->next)
            if (buf->addr && overlaps(buf->addr, sizeof buf->native, addr, size)) buf_detach_addr(b, buf);
    }
    if (b->program_buckets && size <= 256) {
        uint32_t base = addr >> 8;
        for (int d = -1; d <= 1; ++d) {
            A32Program **h = &b->program_buckets[block_bucket(base + (uint32_t)d)];
            while (*h) {
                A32Program *p = *h;
                if (overlaps(p->addr, sizeof(prog_t), addr, size)) {
                    *h = p->hash_next;
                    p->hash_next = NULL;
                    p->addr = 0;
                } else {
                    h = &p->hash_next;
                }
            }
        }
    } else {
        for (A32Program *p = b->programs; p; p = p->next) {
            if (p->addr && overlaps(p->addr, sizeof(prog_t), addr, size)) {
                if (b->program_buckets) {
                    A32Program **h = &b->program_buckets[prog_bucket(p->addr)];
                    while (*h && *h != p) h = &(*h)->hash_next;
                    if (*h) *h = p->hash_next;
                    p->hash_next = NULL;
                }
                p->addr = 0;
            }
        }
    }
}

static int pool_builder(A32Bindings *b, unsigned id, uint32_t *r) {
    int write = id == SLOT_nvnMemoryPoolBuilderSetDefaults || id == SLOT_nvnMemoryPoolBuilderSetDevice ||
                id == SLOT_nvnMemoryPoolBuilderSetStorage || id == SLOT_nvnMemoryPoolBuilderSetFlags;
    void *out = object(b, r[0], sizeof(PoolSpec), 4, write);
    if (!out) return -1;
    PoolSpec s = {0};
    if (id != SLOT_nvnMemoryPoolBuilderSetDefaults) memcpy(&s, out, sizeof s);
    switch (id) {
    case SLOT_nvnMemoryPoolBuilderSetDefaults: break;
    case SLOT_nvnMemoryPoolBuilderSetDevice: s.device = r[1]; break;
    case SLOT_nvnMemoryPoolBuilderSetStorage: s.storage = r[1]; s.bytes = r[2]; break;
    case SLOT_nvnMemoryPoolBuilderSetFlags: s.flags = r[1]; break;
    case SLOT_nvnMemoryPoolBuilderGetDevice: r[0] = s.device; return 1;
    case SLOT_nvnMemoryPoolBuilderGetMemory: r[0] = s.storage; return 1;
    case SLOT_nvnMemoryPoolBuilderGetSize: r[0] = s.bytes; return 1;
    case SLOT_nvnMemoryPoolBuilderGetFlags: r[0] = s.flags; return 1;
    default: return -2;
    }
    memcpy(out, &s, sizeof s);
    return 1;
}

// Use PN's existing resolver for internal calls, including cleanup if
// the guest never requested Finalize. Do not expose extra guest slots.
static void *pool_proc(A32Bindings *b, unsigned id) {
    if (b->nvn[id]) return b->nvn[id];
    if (b->nvn[SLOT_nvnDeviceGetProcAddress]) {
        void *p = (void *)((NVNT_nvnDeviceGetProcAddress)b->nvn[SLOT_nvnDeviceGetProcAddress])(NULL, names[id]);
        if (p) return p;
    }
    return b->nvn_loader ? b->nvn_loader(names[id]) : NULL;
}

// PN retains both the descriptor object's address and its native pool
// pointer. A guest may use the same storage through multiple descriptors.
typedef struct A32Descriptor {
    struct A32Descriptor *next;
    A32Pool *parent;
    uint32_t addr, offset, count;
    int sampler;
    union {
        NVNT_nvnSamplerPoolFinalize sampler;
        NVNT_nvnTexturePoolFinalize texture;
    } finish;
    _Alignas(16) union {
        NVNsamplerPool sampler;
        NVNtexturePool texture;
    } native;
} A32Descriptor;

static uint32_t texture_guest_bytes(const A32Bindings *b) {
    // NVN 53 (SDK <= 10) allocates 0xC0; NVN 55+ shrank NVNtexture to 0x80.
    return b->sdk_major && b->sdk_major <= 10 ? 0xC0 : 0x80;
}

static int scan_non_cmd_objects(const A32Bindings *b, uint32_t addr, uint32_t size,
                                   const void *skip, unsigned *visits) {
    for (const A32Device *d = b->devices; d; d = d->next) {
        if (visits) ++*visits;
        if (overlaps(d->addr, sizeof d->native, addr, size)) return 1;
    }
    uint32_t base = addr >> 8;
    if (b->pool_buckets && size <= 256) {
        for (int d = -1; d <= 1; ++d)
            for (const A32Pool *p = b->pool_buckets[block_bucket(base + (uint32_t)d)]; p; p = p->hash_next) {
                if (visits) ++*visits;
                if ((const void *)p != skip && overlaps(p->addr, sizeof p->native, addr, size)) return 1;
            }
    } else {
        for (const A32Pool *p = b->pools; p; p = p->next) {
            if (visits) ++*visits;
            if ((const void *)p != skip && overlaps(p->addr, sizeof p->native, addr, size)) return 1;
        }
    }
    for (const A32Descriptor *d = b->descriptors; d; d = d->next) {
        if (visits) ++*visits;
        if (overlaps(d->addr, d->sampler ? sizeof(NVNsamplerPool) : sizeof(NVNtexturePool),
                     addr, size)) return 1;
    }
    for (const A32Queue *q = b->queues; q; q = q->next) {
        if (visits) ++*visits;
        if (overlaps(q->addr, sizeof q->native, addr, size)) return 1;
    }
    uint32_t tsz = texture_guest_bytes(b);
    if (b->tex_addr_buckets && size <= 256) {
        for (int d = -1; d <= 1; ++d)
            for (const A32Texture *t = b->tex_addr_buckets[block_bucket(base + (uint32_t)d)]; t; t = t->addr_next) {
                if (visits) ++*visits;
                if ((const void *)t != skip && overlaps(t->addr, tsz, addr, size)) return 1;
            }
    } else {
        for (const A32Texture *t = b->textures; t; t = t->next) {
            if (visits) ++*visits;
            if (t->addr && (const void *)t != skip && overlaps(t->addr, tsz, addr, size)) return 1;
        }
    }
    for (const A32Window *w = b->windows; w; w = w->next) {
        if (visits) ++*visits;
        if (overlaps(w->addr, sizeof w->native, addr, size)) return 1;
    }
    for (const A32Sync *s = b->syncs; s; s = s->next) {
        if (visits) ++*visits;
        if (s->addr && (const void *)s != skip && overlaps(s->addr, sizeof s->native, addr, size)) return 1;
    }
    if (b->buf_addr_buckets && size <= 256) {
        for (int d = -1; d <= 1; ++d)
            for (const A32Buffer *buf = b->buf_addr_buckets[block_bucket(base + (uint32_t)d)]; buf; buf = buf->addr_next) {
                if (visits) ++*visits;
                if ((const void *)buf != skip && overlaps(buf->addr, sizeof buf->native, addr, size)) return 1;
            }
    } else {
        for (const A32Buffer *buf = b->buffers; buf; buf = buf->next) {
            if (visits) ++*visits;
            if (buf->addr && (const void *)buf != skip && overlaps(buf->addr, sizeof buf->native, addr, size)) return 1;
        }
    }
    for (const A32Event *ev = b->events; ev; ev = ev->next) {
        if (visits) ++*visits;
        if ((const void *)ev != skip && overlaps(ev->addr, sizeof ev->native, addr, size)) return 1;
    }
    if (b->program_buckets && size <= 256) {
        for (int d = -1; d <= 1; ++d)
            for (const A32Program *prog = b->program_buckets[block_bucket(base + (uint32_t)d)]; prog; prog = prog->hash_next) {
                if (visits) ++*visits;
                if ((const void *)prog != skip && overlaps(prog->addr, sizeof(prog_t), addr, size)) return 1;
            }
    } else {
        for (const A32Program *prog = b->programs; prog; prog = prog->next) {
            if (visits) ++*visits;
            if (prog->addr && (const void *)prog != skip && overlaps(prog->addr, sizeof(prog_t), addr, size)) return 1;
        }
    }
    return 0;
}

static pthread_once_t g_scan_once = PTHREAD_ONCE_INIT;
static uint64_t g_scan_interval;
static DirtyScanStats g_scan_stats = { .lock = PTHREAD_MUTEX_INITIALIZER };

static void init_scan_stats(void) { g_scan_interval = dirty_scan_interval(); }

static int object_overlaps_non_cmd(const A32Bindings *b, uint32_t addr, uint32_t size,
                                   const void *skip) {
    pthread_once(&g_scan_once, init_scan_stats);
    unsigned visited = 0;
    int hit = scan_non_cmd_objects(b, addr, size, skip, g_scan_interval ? &visited : NULL);
    if (g_scan_interval)
        dirty_scan_record(&g_scan_stats, g_scan_interval, "arm32_overlap", 1, visited, 0, 0);
    return hit;
}

// Diagnostic (6W.0): the first host object a refused nvnBufferInitialize's object overlaps,
// with whether its guest stamp (where it has one) is still in place.
static void describe_overlap(A32Bindings *b, uint32_t addr, uint32_t size) {
#define HIT(kind, a, n, magic, tok) do { if ((a) && overlaps((a), (n), addr, size)) { \
        uint64_t t_ = 0; int st_ = (magic) ? read_stamp_full(b, (a), (magic), &t_) : -1; \
        fprintf(stderr, "[a32] overlap: %s at 0x%x (%u bytes)%s\n", kind, (unsigned)(a), (unsigned)(n), \
                st_ < 0 ? "" : st_ && t_ == (tok) ? ", stamp intact" : ", stamp gone (guest memory reused)"); return; } } while (0)
    for (const A32Device *d = b->devices; d; d = d->next) HIT("device", d->addr, sizeof d->native, 0, 0);
    for (const A32Pool *p = b->pools; p; p = p->next) HIT("memory pool", p->addr, sizeof p->native, 0, 0);
    for (const A32Descriptor *d = b->descriptors; d; d = d->next)
        HIT(d->sampler ? "sampler pool" : "texture pool", d->addr, d->sampler ? sizeof(NVNsamplerPool) : sizeof(NVNtexturePool), 0, 0);
    for (const A32Queue *q = b->queues; q; q = q->next) HIT("queue", q->addr, sizeof q->native, 0, 0);
    for (const A32Texture *t = b->textures; t; t = t->next) HIT("texture", t->addr, texture_guest_bytes(b), A32_MAGIC_TEX, t->token);
    for (const A32Window *w = b->windows; w; w = w->next) HIT("window", w->addr, sizeof w->native, 0, 0);
    for (const A32Sync *s = b->syncs; s; s = s->next) HIT("sync", s->addr, sizeof s->native, A32_MAGIC_SYN, s->token);
    for (const A32Buffer *x = b->buffers; x; x = x->next) HIT("buffer", x->addr, sizeof x->native, A32_MAGIC_BUF, x->token);
    for (const A32Event *ev = b->events; ev; ev = ev->next) HIT("event", ev->addr, sizeof ev->native, A32_MAGIC_EV, ev->token);
    for (const A32Program *prog = b->programs; prog; prog = prog->next) HIT("program", prog->addr, sizeof(prog_t), A32_MAGIC_PRG, prog->token);
    for (const A32CmdBuf *cmd = b->cmds; cmd; cmd = cmd->next) HIT("command buffer", cmd->addr, sizeof cmd->native, 0, 0);
#undef HIT
    fprintf(stderr, "[a32] overlap: none found\n");
}

static int object_overlaps_inner(const A32Bindings *b, uint32_t addr, uint32_t size,
                                 const void *skip, int skip_idle_cmds) {
    if (object_overlaps_non_cmd(b, addr, size, skip)) return 1;
    uint32_t base = addr >> 8;
    if (b->cmd_buckets && size <= 256) {
        for (int d = -1; d <= 1; ++d) {
            for (const A32CmdBuf *cmd = b->cmd_buckets[block_bucket(base + (uint32_t)d)]; cmd; cmd = cmd->hash_next) {
                if ((const void *)cmd == skip) continue;
                if (!overlaps(cmd->addr, sizeof cmd->native, addr, size)) continue;
                if (skip_idle_cmds && !((const cmd_t *)&cmd->native)->recording) continue;
                return 1;
            }
        }
    } else {
        for (const A32CmdBuf *cmd = b->cmds; cmd; cmd = cmd->next) {
            if ((const void *)cmd == skip) continue;
            if (!overlaps(cmd->addr, sizeof cmd->native, addr, size)) continue;
            if (skip_idle_cmds && !((const cmd_t *)&cmd->native)->recording) continue;
            return 1;
        }
    }
    return 0;
}

static int object_overlaps_except(const A32Bindings *b, uint32_t addr, uint32_t size,
                                  const void *skip) {
    return object_overlaps_inner(b, addr, size, skip, 0);
}

static int object_overlaps(const A32Bindings *b, uint32_t addr, uint32_t size) {
    return object_overlaps_except(b, addr, size, NULL);
}

static void release_descriptor(A32Bindings *b, A32Descriptor **link) {
    A32Descriptor *d = *link;
    *link = d->next;
    if (d->sampler) d->finish.sampler(&d->native.sampler);
    else d->finish.texture(&d->native.texture);
    --d->parent->children;
    --d->parent->desc_children;
    --b->descriptor_count;
    free(d);
}

static int init_descriptor(A32Bindings *b, unsigned id, void *fn, uint32_t *r) {
    int sampler = id == SLOT_nvnSamplerPoolInitialize;
    uint32_t addr = r[0], offset = r[2], count = r[3];
    uint32_t size = sampler ? sizeof(NVNsamplerPool) : sizeof(NVNtexturePool);
    if (!object(b, addr, size, 4, 1) || (int32_t)offset < 0 || (int32_t)count <= 0) return -1;
    if (object_overlaps(b, addr, size)) return -1;
    A32Pool *parent = NULL;
    for (A32Pool *p = b->pools; p; p = p->next)
        if (p->addr == r[1]) parent = p;
    if (!parent || offset > parent->bytes) return -1;

    NVNT_nvnDeviceGetInteger query = (NVNT_nvnDeviceGetInteger)pool_proc(b, SLOT_nvnDeviceGetInteger);
    void *finish = pool_proc(b, sampler ? SLOT_nvnSamplerPoolFinalize : SLOT_nvnTexturePoolFinalize);
    if (!query || !finish) return -2;
    int stride = 0, maximum = 0;
    query(NULL, sampler ? NVN_DEVICE_INFO_SAMPLER_DESCRIPTOR_SIZE : NVN_DEVICE_INFO_TEXTURE_DESCRIPTOR_SIZE, &stride);
    query(NULL, sampler ? NVN_DEVICE_INFO_MAX_SAMPLER_POOL_SIZE : NVN_DEVICE_INFO_MAX_TEXTURE_POOL_SIZE, &maximum);
    if (stride <= 0 || maximum <= 0 || count > (uint32_t)maximum ||
        count > (parent->bytes - offset) / (uint32_t)stride) {
        fprintf(stderr, "[a32] invalid %s offset %u count %u capacity %u\n",
                names[id], offset, count, parent->bytes);
        return -1;
    }
    if (b->descriptor_count >= 4096) { r[0] = 0; return 1; }
    A32Descriptor *d = calloc(1, sizeof *d);
    if (!d) { r[0] = 0; return 1; }
    d->parent = parent;
    d->addr = addr;
    d->offset = offset;
    d->count = count;
    d->sampler = sampler;
    if (sampler) {
        d->finish.sampler = (NVNT_nvnSamplerPoolFinalize)finish;
        r[0] = ((NVNT_nvnSamplerPoolInitialize)fn)(&d->native.sampler, &parent->native,
                                                   (ptrdiff_t)offset, (int)count);
    } else {
        d->finish.texture = (NVNT_nvnTexturePoolFinalize)finish;
        r[0] = ((NVNT_nvnTexturePoolInitialize)fn)(&d->native.texture, &parent->native,
                                                   (ptrdiff_t)offset, (int)count);
    }
    if (b->descriptor_logs++ < 8 || !r[0])
        fprintf(stderr, "[a32] %s count %u offset %u returned %u\n", names[id], count, offset, r[0]);
    if (!r[0]) { free(d); return 1; }
    d->next = b->descriptors;
    b->descriptors = d;
    ++parent->children;
    ++parent->desc_children;
    ++b->descriptor_count;
    return 1;
}

static int descriptor_call(A32Bindings *b, unsigned id, void *fn, uint32_t *r, int sampler) {
    A32Descriptor **link = &b->descriptors;
    while (*link && (*link)->addr != r[0]) link = &(*link)->next;
    A32Descriptor *d = *link;
    if (!d || d->sampler != sampler) return -1;
    // PN's three getters return the inputs retained by Initialize. Return
    // their original guest representations, including the pool address.
    switch (id) {
    case SLOT_nvnSamplerPoolGetMemoryPool: case SLOT_nvnTexturePoolGetMemoryPool:
        r[0] = d->parent->addr; break;
    case SLOT_nvnSamplerPoolGetMemoryOffset: case SLOT_nvnTexturePoolGetMemoryOffset:
        r[0] = d->offset; break;
    case SLOT_nvnSamplerPoolGetSize: case SLOT_nvnTexturePoolGetSize:
        r[0] = d->count; break;
    case SLOT_nvnSamplerPoolFinalize: case SLOT_nvnTexturePoolFinalize:
        release_descriptor(b, link); break;
    case SLOT_nvnSamplerPoolSetDebugLabel:
        ((NVNT_nvnSamplerPoolSetDebugLabel)fn)(&d->native.sampler, NULL); break;
    case SLOT_nvnTexturePoolSetDebugLabel:
        ((NVNT_nvnTexturePoolSetDebugLabel)fn)(&d->native.texture, NULL); break;
    default: return -2;
    }
    return 1;
}

void a32_close_pools(A32Bindings *b) {
    while (b->windows) release_window(b, &b->windows);
    while (b->queues) release_queue(b, &b->queues);
    while (b->cmds) release_cmd(b, &b->cmds);
    a32_drain_retired_cmds(b);
    b->cmds_tail = NULL;
    free(b->cmd_buckets);
    b->cmd_buckets = NULL;
    b->cmd_finish_fn = NULL;
    while (b->programs) release_program(b, &b->programs);
    free(b->program_buckets);
    b->program_buckets = NULL;
    while (b->syncs) release_sync(b, &b->syncs);
    while (b->events) release_event(b, &b->events);
    while (b->buffers) release_buffer(b, &b->buffers);
    free(b->buf_addr_buckets);
    free(b->buf_tok_buckets);
    b->buf_addr_buckets = b->buf_tok_buckets = NULL;
    b->buf_tok_mask = 0;
    while (b->descriptors) release_descriptor(b, &b->descriptors);
    while (b->textures) release_texture(b, &b->textures);
    free(b->tex_addr_buckets);
    free(b->tex_tok_buckets);
    b->tex_addr_buckets = b->tex_tok_buckets = NULL;
    while (b->pools) release_pool(b, &b->pools);
    free(b->pool_buckets);
    free(b->reg_pools);
    b->pool_buckets = NULL;
    b->reg_pools = NULL;
    b->virtual_pools = NULL;
    b->reg_pool_count = b->reg_pool_cap = 0;
    while (b->devices) release_device(b, &b->devices);
    pthread_mutex_lock(&g_handle_mu);
    free(b->cmd_handles);
    b->cmd_handles = NULL;
    b->cmd_handle_count = b->cmd_handle_cap = 0;
    pthread_mutex_unlock(&g_handle_mu);
    free(b->diag_lists);
    b->diag_lists = NULL;
}

static int init_device(A32Bindings *b, void *fn, uint32_t *r) {
    const NVNdeviceBuilder *builder = object(b, r[1], sizeof *builder, 4, 0);
    if (!builder || !object(b, r[0], sizeof(NVNdevice), 4, 1) ||
        object_overlaps(b, r[0], sizeof(NVNdevice))) return -1;
    if (b->device_count >= 64) { r[0] = 0; return 1; }
    NVNT_nvnDeviceFinalize finish = (NVNT_nvnDeviceFinalize)pool_proc(b, SLOT_nvnDeviceFinalize);
    if (!finish) return -2;
    A32Device *d = calloc(1, sizeof *d);
    if (!d) { r[0] = 0; return 1; }
    d->addr = r[0];
    d->finish = finish;
    r[0] = ((NVNT_nvnDeviceInitialize)fn)(&d->native, builder);
    fprintf(stderr, "[a32] nvnDeviceInitialize returned %u\n", r[0]);
    if (!r[0]) { free(d); return 1; }
    d->next = b->devices;
    b->devices = d;
    ++b->device_count;
    return 1;
}

static int init_pool(A32Bindings *b, uint32_t *r) {
    PoolSpec s;
    const void *src = object(b, r[1], sizeof s, 4, 0);
    if (!src || !object(b, r[0], sizeof(NVNmemoryPool), 4, 1)) return -1;
    memcpy(&s, src, sizeof s);
    int is_virtual = (s.flags & NVN_MEMORY_POOL_FLAGS_VIRTUAL) != 0;
    void *mem = NULL;
    if (is_virtual) {
        if (!s.bytes || s.storage) return -1;
    } else {
        // Only persistent heap memory can back PN's retained pointer.
        if (!s.bytes || s.storage < ARM32_HEAP_START ||
            (uint64_t)s.storage + s.bytes > ARM32_HEAP_START + (uint64_t)ARM32_HEAP_SIZE) return -1;
        mem = object(b, s.storage, s.bytes, 1, 1);
        if (!mem) return -1;
    }
    A32Device *dev = s.device ? find_device(b, s.device) : NULL;
    if ((s.device && !dev) || object_overlaps(b, r[0], sizeof(NVNmemoryPool))) return -1;
    if (b->pool_count >= 4096) { r[0] = 0; return 1; }
#define POOL_PROC(name) ((NVNT_##name)pool_proc(b, SLOT_##name))
    NVNT_nvnMemoryPoolBuilderSetDefaults defaults = POOL_PROC(nvnMemoryPoolBuilderSetDefaults);
    NVNT_nvnMemoryPoolBuilderSetDevice set_device = POOL_PROC(nvnMemoryPoolBuilderSetDevice);
    NVNT_nvnMemoryPoolBuilderSetStorage storage = POOL_PROC(nvnMemoryPoolBuilderSetStorage);
    NVNT_nvnMemoryPoolBuilderSetFlags flags = POOL_PROC(nvnMemoryPoolBuilderSetFlags);
    NVNT_nvnMemoryPoolFinalize finish = POOL_PROC(nvnMemoryPoolFinalize);
#undef POOL_PROC
    if (!defaults || !set_device || !storage || !flags || !finish) return -2;
    _Alignas(16) NVNmemoryPoolBuilder builder = {0};
    defaults(&builder);
    set_device(&builder, dev ? &dev->native : NULL);
    storage(&builder, mem, s.bytes);
    flags(&builder, (int32_t)s.flags);
    A32Pool *p = calloc(1, sizeof *p);
    if (!p) { r[0] = 0; return 1; }
    p->device = dev;
    p->addr = r[0];
    p->storage = is_virtual ? 0 : s.storage;
    p->host_base = is_virtual ? NULL : (uint8_t *)mem;
    p->is_virtual = is_virtual;
    if (is_virtual) {
        if (!b->next_vgpu) b->next_vgpu = 0x0000000100000000ull;
        uint64_t span = ((uint64_t)s.bytes + 0xffffu) & ~0xffffull;
        if (b->next_vgpu > (1ull << 40) - span) { free(p); r[0] = 0; return 1; }
        p->vgpu_base = b->next_vgpu;
        b->next_vgpu += span;
    }
    if (!b->pool_buckets) {
        b->pool_buckets = calloc(A32_HASH_BUCKETS, sizeof *b->pool_buckets);
        if (!b->pool_buckets) { free(p); r[0] = 0; return 1; }
    }
    if (!is_virtual && b->reg_pool_count == b->reg_pool_cap) {
        unsigned cap = b->reg_pool_cap ? b->reg_pool_cap * 2u : 64u;
        A32PoolSpan *grown = realloc(b->reg_pools, cap * sizeof *grown);
        if (!grown) { free(p); r[0] = 0; return 1; }
        b->reg_pools = grown;
        b->reg_pool_cap = cap;
    }
    p->bytes = s.bytes;
    p->finish = finish;
    if (b->pool_logs < 4)
        fprintf(stderr, "[a32] nvnMemoryPoolInitialize bytes %u flags %#x\n", s.bytes, s.flags);
    r[0] = ((NVNT_nvnMemoryPoolInitialize)b->nvn[SLOT_nvnMemoryPoolInitialize])(&p->native, &builder);
    if (b->pool_logs++ < 4 || !r[0])
        fprintf(stderr, "[a32] nvnMemoryPoolInitialize returned %u\n", r[0]);
    if (!r[0]) { free(p); return 1; }
    if (is_virtual) (void)pool_proc(b, SLOT_nvnMemoryPoolGetBufferAddress);
    p->token = ++b->obj_serial;
    p->next = b->pools;
    b->pools = p;
    unsigned bk = addr_bucket(p->addr);
    p->hash_next = b->pool_buckets[bk];
    b->pool_buckets[bk] = p;
    if (is_virtual) {
        p->virt_next = b->virtual_pools;
        b->virtual_pools = p;
    } else {
        unsigned lo = 0, hi = b->reg_pool_count;
        while (lo < hi) {
            unsigned mid = lo + (hi - lo) / 2u;
            if (b->reg_pools[mid].storage <= p->storage) lo = mid + 1u;
            else hi = mid;
        }
        if (lo < b->reg_pool_count)
            memmove(&b->reg_pools[lo + 1u], &b->reg_pools[lo],
                    (b->reg_pool_count - lo) * sizeof *b->reg_pools);
        b->reg_pools[lo] = (A32PoolSpan){p->storage, p->bytes, p->host_base};
        ++b->reg_pool_count;
    }
    if (dev) ++dev->children;
    ++b->pool_count;
    return 1;
}

static int pool_call(A32Bindings *b, unsigned id, void *fn, uint32_t *r) {
    // Only Finalize unlinks the pool, so only it walks the list; the rest look it up by hash (a
    // walk on every pool call was 12 % of Pikmin 3 Deluxe's game thread on day 2).
    A32Pool **link = &b->pools;
    A32Pool *p;
    if (id == SLOT_nvnMemoryPoolFinalize) {
        while (*link && (*link)->addr != r[0]) link = &(*link)->next;
        p = *link;
    } else {
        p = find_pool(b, r[0]);
    }
    if (!p) {
        if (id == SLOT_nvnMemoryPoolFinalize)
            fprintf(stderr, "[a32] nvnMemoryPoolFinalize: unknown pool 0x%x\n", r[0]);
        return -1;
    }
    NVNmemoryPool *pool = &p->native;
    switch (id) {
    case SLOT_nvnMemoryPoolFinalize: {
        if (p->desc_children) {
            fprintf(stderr, "[a32] nvnMemoryPoolFinalize: pool 0x%x has %u active descriptors\n",
                    p->addr, p->desc_children);
            return -1;
        }
        for (A32Texture *t = b->textures; t; t = t->next) {
            if (t->pool == p && t->windows) {
                fprintf(stderr, "[a32] nvnMemoryPoolFinalize: pool 0x%x has window texture 0x%x\n",
                        p->addr, t->addr);
                return -1;
            }
        }
        unsigned ntex = 0, nbuf = 0, nev = 0;
        for (A32Event **el = &b->events; *el; ) {
            A32Event *ev = *el;
            if (ev->pool != p) { el = &ev->next; continue; }
            if (ev->addr && read_stamp(b, ev->addr, A32_MAGIC_EV) == ev->token)
                stamp_guest(b, ev->addr, A32_MAGIC_EV, 0);
            release_event(b, el);
            ++nev;
        }
        for (A32Buffer **bl = &b->buffers; *bl; ) {
            A32Buffer *buf = *bl;
            if (buf->pool != p) { bl = &buf->next; continue; }
            if (buf->addr && read_stamp(b, buf->addr, A32_MAGIC_BUF) == buf->token)
                stamp_guest(b, buf->addr, A32_MAGIC_BUF, 0);
            release_buffer(b, bl);
            ++nbuf;
        }
        for (A32Texture **tl = &b->textures; *tl; ) {
            A32Texture *t = *tl;
            if (t->pool != p) { tl = &t->next; continue; }
            if (t->addr && read_stamp(b, t->addr, A32_MAGIC_TEX) == t->token)
                stamp_guest(b, t->addr, A32_MAGIC_TEX, 0);
            release_texture(b, tl);
            ++ntex;
        }
        b->cascaded_tex += ntex;
        b->cascaded_buf += nbuf;
        b->cascaded_ev += nev;
        if ((ntex || nbuf || nev) && b->cascade_logs++ < 64)
            fprintf(stderr, "[a32] nvnMemoryPoolFinalize 0x%x cascaded %u tex %u buf %u ev\n",
                    p->addr, ntex, nbuf, nev);
        if (p->children) {
            fprintf(stderr, "[a32] nvnMemoryPoolFinalize: pool 0x%x still has %u children\n",
                    p->addr, p->children);
            return -1;
        }
        release_pool(b, link);
        break;
    }
    case SLOT_nvnMemoryPoolGetFlags: r[0] = ((NVNT_nvnMemoryPoolGetFlags)fn)(pool); break;
    case SLOT_nvnMemoryPoolGetSize: {
        size_t n = ((NVNT_nvnMemoryPoolGetSize)fn)(pool);
        if (n != p->bytes) return -1;
        r[0] = (uint32_t)n;
        break;
    }
    case SLOT_nvnMemoryPoolMap:
    case SLOT_nvnMemoryPoolGetBufferAddress: {
        int gpu = id == SLOT_nvnMemoryPoolGetBufferAddress;
        if (p->is_virtual) {
            if (!gpu) { r[0] = 0; break; }
            uint64_t addr = ((NVNT_nvnMemoryPoolGetBufferAddress)fn)(pool);
            uint64_t g = addr ? p->vgpu_base : 0;
            r[0] = (uint32_t)g;
            r[1] = (uint32_t)(g >> 32);
            break;
        }
        // PN represents buffer addresses with host pointers. Use guest
        // addresses for the guest's arithmetic. GPU consumers translate
        // these back via translate_gpu_addr before forwarding to PN.
        uint64_t addr = gpu ? ((NVNT_nvnMemoryPoolGetBufferAddress)fn)(pool)
                            : (uintptr_t)((NVNT_nvnMemoryPoolMap)fn)(pool);
        if (addr && addr != (uintptr_t)object(b, p->storage, p->bytes, 1, 1)) return -1;
        r[0] = addr ? p->storage : 0;
        if (gpu) r[1] = 0; // AAPCS32 uint64_t return
        break;
    }
    case SLOT_nvnMemoryPoolMapVirtual: {
        // ARM32 NVNmappingRequest is 0x28 (40) bytes: { u32 phys, u32 pad, i64 poff, i64 voff, u64 size, i32 sc, u32 pad }.
        typedef struct { NVNmemoryPool *phys; int64_t poff, voff; uint64_t size; int32_t sc, pad; } HostMapReq;
        _Static_assert(sizeof(HostMapReq) == 0x28, "NVNmappingRequest host layout");
        int32_t n = (int32_t)r[1];
        if (!p->is_virtual || n < 0 || n > 1024) return -1;
        const uint8_t *src = n ? object(b, r[2], (uint32_t)n * 40u, 4, 0) : NULL;
        if (n && !src) return -1;
        HostMapReq local[16], *reqs = local;
        if (n > 16) {
            reqs = calloc((size_t)n, sizeof *reqs);
            if (!reqs) { r[0] = 0; break; }
        }
        for (int i = 0; i < n; ++i) {
            const uint8_t *e = src + (uint32_t)i * 40u;
            uint32_t gphys = rd(e);
            A32Pool *ph = NULL;
            if (gphys) {
                ph = find_pool(b, gphys);
                if (!ph || ph->is_virtual) {
                    if (reqs != local) free(reqs);
                    return -1;
                }
            }
            reqs[i].phys = ph ? &ph->native : NULL;
            reqs[i].poff = (int64_t)((uint64_t)rd(e + 8) | ((uint64_t)rd(e + 12) << 32));
            reqs[i].voff = (int64_t)((uint64_t)rd(e + 16) | ((uint64_t)rd(e + 20) << 32));
            reqs[i].size = (uint64_t)rd(e + 24) | ((uint64_t)rd(e + 28) << 32);
            reqs[i].sc = (int32_t)rd(e + 32);
            reqs[i].pad = 0;
            // Validate the entire batch before PN can drop its reservation.
            // Keep the sparse path's page checks even on a whole-pool alias.
            uint64_t vo = (uint64_t)reqs[i].voff, po = (uint64_t)reqs[i].poff, len = reqs[i].size;
            if (((vo | po | len) & 4095) || vo > p->bytes || len > p->bytes - vo ||
                (ph && (po > ph->bytes || len > ph->bytes - po))) {
                if (reqs != local) free(reqs);
                r[0] = 0;
                return 1;
            }
        }
        // A texture or recorded address can already point into the reservation.
        // Never let the first request detach it in that case or for a batch.
        pool_t *native = (pool_t *)pool;
        if (n && native->vp && !native->vmode &&
            (n > 1 || p->children || p->desc_children || p->vaddr_used))
            native->vmode = 2;
        r[0] = ((NVNT_nvnMemoryPoolMapVirtual)fn)(pool, n, n ? (const NVNmappingRequest *)reqs : NULL);
        if (b->pool_logs++ < 16 || !r[0]) {
            fprintf(stderr, "[a32] nvnMemoryPoolMapVirtual n %d", n);
            if (n > 0) fprintf(stderr, " phys 0x%x poff 0x%llx voff 0x%llx size 0x%llx sc %d",
                               rd(src), (unsigned long long)reqs[0].poff, (unsigned long long)reqs[0].voff,
                               (unsigned long long)reqs[0].size, reqs[0].sc);
            fprintf(stderr, " returned %u mode=%d children=%u\n", r[0], native->vmode, p->children);
        }
        if (reqs != local) free(reqs);
        break;
    }
    case SLOT_nvnMemoryPoolFlushMappedRange:
    case SLOT_nvnMemoryPoolInvalidateMappedRange:
        if ((int32_t)r[1] < 0 || r[1] > p->bytes || r[2] > p->bytes - r[1]) return -1;
        if (id == SLOT_nvnMemoryPoolFlushMappedRange)
            ((NVNT_nvnMemoryPoolFlushMappedRange)fn)(pool, (int32_t)r[1], r[2]);
        else ((NVNT_nvnMemoryPoolInvalidateMappedRange)fn)(pool, (int32_t)r[1], r[2]);
        break;
    case SLOT_nvnMemoryPoolSetDebugLabel:
        // PN ignores the label. Do not forward an unbounded guest string.
        ((NVNT_nvnMemoryPoolSetDebugLabel)fn)(pool, NULL);
        break;
    default: return -2;
    }
    return 1;
}

// PN's builder contains a native device pointer. Persist only the guest
// device address and the value-type sampler parameters so copies work.
typedef struct {
    uint32_t device, reserved;
    samp_par params;
} GuestSamplerBuilder;
typedef union {
    NVNsamplerBuilder native;
    samp_builder_t fields;
} HostSamplerBuilder;
_Static_assert(sizeof(GuestSamplerBuilder) <= sizeof(NVNsamplerBuilder), "sampler builder extent");
_Static_assert(sizeof(samp_t) == sizeof(NVNsampler) && offsetof(samp_t, p) == 8,
               "review sampler ABI before forwarding opaque objects");

static int read_builder(A32Bindings *b, uint32_t addr, HostSamplerBuilder *out) {
    GuestSamplerBuilder g;
    const void *src = object(b, addr, sizeof g, 4, 0);
    if (!src) return 0;
    memcpy(&g, src, sizeof g);
    out->fields.p = g.params;
    A32Device *dev = g.device ? find_device(b, g.device) : NULL;
    out->fields.dev = dev ? &dev->native : NULL;
    return !g.device || dev != NULL;
}

static int set_sampler(A32Bindings *b, unsigned id, void *fn, uint32_t *r, const uint8_t *vfp) {
    GuestSamplerBuilder g;
    void *dst = object(b, r[0], sizeof g, 4, 1);
    if (!dst) return -1;
    memcpy(&g, dst, sizeof g);
    HostSamplerBuilder tmp = {0};
    NVNsamplerBuilder *builder = &tmp.native;
    // Defaults preserves the device. Never interpret uninitialized builder
    // bytes as a native pointer, even on the first call.
    if (id != SLOT_nvnSamplerBuilderSetDefaults) tmp.fields.p = g.params;
    switch (id) {
    case SLOT_nvnSamplerBuilderSetDefaults:
        ((NVNT_nvnSamplerBuilderSetDefaults)fn)(builder);
        break;
    case SLOT_nvnSamplerBuilderSetDevice: {
        A32Device *dev = r[1] ? find_device(b, r[1]) : NULL;
        if (r[1] && !dev) return -1;
        ((NVNT_nvnSamplerBuilderSetDevice)fn)(builder, dev ? &dev->native : NULL);
        g.device = r[1];
        break;
    }
    case SLOT_nvnSamplerBuilderSetMinMagFilter:
        ((NVNT_nvnSamplerBuilderSetMinMagFilter)fn)(builder, (NVNminFilter)r[1], (NVNmagFilter)r[2]);
        break;
    case SLOT_nvnSamplerBuilderSetWrapMode:
        ((NVNT_nvnSamplerBuilderSetWrapMode)fn)(builder, (NVNwrapMode)r[1],
                                                (NVNwrapMode)r[2], (NVNwrapMode)r[3]);
        break;
    case SLOT_nvnSamplerBuilderSetCompare:
        ((NVNT_nvnSamplerBuilderSetCompare)fn)(builder, (NVNcompareMode)r[1], (NVNcompareFunc)r[2]);
        break;
    case SLOT_nvnSamplerBuilderSetReductionFilter:
        ((NVNT_nvnSamplerBuilderSetReductionFilter)fn)(builder, (NVNsamplerReduction)r[1]);
        break;
    case SLOT_nvnSamplerBuilderSetLodClamp: case SLOT_nvnSamplerBuilderSetLodBias:
    case SLOT_nvnSamplerBuilderSetMaxAnisotropy: case SLOT_nvnSamplerBuilderSetLodSnap: {
        // AAPCS-VFP assigns these arguments to s0 and s1 in the saved q0.
        if (!vfp) return -1;
        float f[2];
        memcpy(f, vfp, sizeof f);
        if (id == SLOT_nvnSamplerBuilderSetLodClamp)
            ((NVNT_nvnSamplerBuilderSetLodClamp)fn)(builder, f[0], f[1]);
        else if (id == SLOT_nvnSamplerBuilderSetLodBias)
            ((NVNT_nvnSamplerBuilderSetLodBias)fn)(builder, f[0]);
        else if (id == SLOT_nvnSamplerBuilderSetMaxAnisotropy)
            ((NVNT_nvnSamplerBuilderSetMaxAnisotropy)fn)(builder, f[0]);
        else ((NVNT_nvnSamplerBuilderSetLodSnap)fn)(builder, f[0]);
        break;
    }
    case SLOT_nvnSamplerBuilderSetBorderColor: case SLOT_nvnSamplerBuilderSetBorderColori:
    case SLOT_nvnSamplerBuilderSetBorderColorui: {
        const void *color = object(b, r[1], 16, 4, 0);
        if (!color) return -1;
        if (id == SLOT_nvnSamplerBuilderSetBorderColor)
            ((NVNT_nvnSamplerBuilderSetBorderColor)fn)(builder, color);
        else if (id == SLOT_nvnSamplerBuilderSetBorderColori)
            ((NVNT_nvnSamplerBuilderSetBorderColori)fn)(builder, color);
        else ((NVNT_nvnSamplerBuilderSetBorderColorui)fn)(builder, color);
        break;
    }
    default: return -2;
    }
    g.reserved = 0;
    g.params = tmp.fields.p;
    memcpy(dst, &g, sizeof g);
    return 1;
}

// hle_nvn.c clears the full historical 96-byte object for NVN 53.
// Samplers contain a magic, a padding word and scalar data only.
static NVNsampler *sampler_object(A32Bindings *b, uint32_t addr, int write, int creating) {
    unsigned bytes = b->sdk_major && b->sdk_major <= 10 ? 0x60 : sizeof(NVNsampler);
    NVNsampler *s = object(b, addr, bytes, 4, write);
    if (s && !creating && rd((const uint8_t *)s) != MAGIC('S','M','P',0)) return NULL;
    return s;
}

static int sampler_call(A32Bindings *b, unsigned id, void *fn, uint32_t *r, uint8_t *vfp) {
    if (id == SLOT_nvnSamplerCompare) {
        unsigned bytes = b->sdk_major && b->sdk_major <= 10 ? 0x60 : sizeof(NVNsampler);
        const NVNsampler *s0 = object(b, r[0], bytes, 4, 0), *s1 = object(b, r[1], bytes, 4, 0);
        if (!s0 || !s1) return -1;
        int ok0 = rd((const uint8_t *)s0) == MAGIC('S','M','P',0);
        int ok1 = rd((const uint8_t *)s1) == MAGIC('S','M','P',0);
        if (ok0 && ok1) r[0] = ((NVNT_nvnSamplerCompare)fn)(s0, s1);
        else if (ok0 || ok1) r[0] = 0;
        else r[0] = memcmp(s0, s1, bytes) == 0;
        return 1;
    }
    HostSamplerBuilder tmp = {0};
    int init = id == SLOT_nvnSamplerInitialize;
    int write = init || id == SLOT_nvnSamplerFinalize;
    NVNsampler *s = sampler_object(b, r[0], write, init);
    if (!s) return -1;
    switch (id) {
    case SLOT_nvnSamplerInitialize:
        if (!read_builder(b, r[1], &tmp)) return -1;
        r[0] = ((NVNT_nvnSamplerInitialize)fn)(s, &tmp.native);
        if (b->sampler_logs++ < 2)
            fprintf(stderr, "[a32] nvnSamplerInitialize returned %u\n", r[0]);
        break;
    case SLOT_nvnSamplerFinalize: ((NVNT_nvnSamplerFinalize)fn)(s); break;
    case SLOT_nvnSamplerSetDebugLabel: ((NVNT_nvnSamplerSetDebugLabel)fn)(s, NULL); break;
    case SLOT_nvnSamplerGetMinMagFilter: {
        NVNminFilter *mi = r[1] ? object(b, r[1], 4, 4, 1) : NULL;
        NVNmagFilter *ma = r[2] ? object(b, r[2], 4, 4, 1) : NULL;
        if ((r[1] && !mi) || (r[2] && !ma)) return -1;
        ((NVNT_nvnSamplerGetMinMagFilter)fn)(s, mi, ma);
        break;
    }
    case SLOT_nvnSamplerGetWrapMode: {
        NVNwrapMode *wa = r[1] ? object(b, r[1], 4, 4, 1) : NULL;
        NVNwrapMode *wb = r[2] ? object(b, r[2], 4, 4, 1) : NULL;
        NVNwrapMode *wc = r[3] ? object(b, r[3], 4, 4, 1) : NULL;
        if ((r[1] && !wa) || (r[2] && !wb) || (r[3] && !wc)) return -1;
        ((NVNT_nvnSamplerGetWrapMode)fn)(s, wa, wb, wc);
        break;
    }
    case SLOT_nvnSamplerGetLodClamp: {
        float *lo = r[1] ? object(b, r[1], 4, 4, 1) : NULL;
        float *hi = r[2] ? object(b, r[2], 4, 4, 1) : NULL;
        if ((r[1] && !lo) || (r[2] && !hi)) return -1;
        ((NVNT_nvnSamplerGetLodClamp)fn)(s, lo, hi);
        break;
    }
    case SLOT_nvnSamplerGetLodBias:
    case SLOT_nvnSamplerGetMaxAnisotropy: {
        if (!vfp) return -1;
        float f = id == SLOT_nvnSamplerGetLodBias ? ((NVNT_nvnSamplerGetLodBias)fn)(s)
                                                  : ((NVNT_nvnSamplerGetMaxAnisotropy)fn)(s);
        memcpy(vfp, &f, sizeof f);
        break;
    }
    case SLOT_nvnSamplerGetCompare: {
        NVNcompareMode *m = r[1] ? object(b, r[1], 4, 4, 1) : NULL;
        NVNcompareFunc *f = r[2] ? object(b, r[2], 4, 4, 1) : NULL;
        if ((r[1] && !m) || (r[2] && !f)) return -1;
        ((NVNT_nvnSamplerGetCompare)fn)(s, m, f);
        break;
    }
    case SLOT_nvnSamplerGetBorderColor:
    case SLOT_nvnSamplerGetBorderColori:
    case SLOT_nvnSamplerGetBorderColorui: {
        void *c = object(b, r[1], 16, 4, 1);
        if (!c) return -1;
        if (id == SLOT_nvnSamplerGetBorderColor) ((NVNT_nvnSamplerGetBorderColor)fn)(s, c);
        else if (id == SLOT_nvnSamplerGetBorderColori) ((NVNT_nvnSamplerGetBorderColori)fn)(s, c);
        else ((NVNT_nvnSamplerGetBorderColorui)fn)(s, c);
        break;
    }
    case SLOT_nvnSamplerGetReductionFilter:
        r[0] = (uint32_t)((NVNT_nvnSamplerGetReductionFilter)fn)(s); break;
    case SLOT_nvnSamplerGetDebugID: {
        uint64_t dbg = ((NVNT_nvnSamplerGetDebugID)fn)(s);
        r[0] = (uint32_t)dbg; r[1] = (uint32_t)(dbg >> 32);
        break;
    }
    default: return -2;
    }
    return 1;
}

static int register_sampler(A32Bindings *b, unsigned id, void *fn, uint32_t *r) {
    A32Descriptor *d = b->descriptors;
    while (d && d->addr != r[0]) d = d->next;
    if (!d || !d->sampler || r[1] >= d->count) return -1;
    // PN handles reserved slots and per-pool ID translation. The Vulkan
    // backend copies samp_par synchronously, including for the builder.
    if (id == SLOT_nvnSamplerPoolRegisterSamplerBuilder) {
        HostSamplerBuilder tmp = {0};
        if (!read_builder(b, r[2], &tmp)) return -1;
        ((NVNT_nvnSamplerPoolRegisterSamplerBuilder)fn)(&d->native.sampler, (int)r[1], &tmp.native);
    } else {
        const NVNsampler *s = sampler_object(b, r[2], 0, 0);
        if (!s) return -1;
        ((NVNT_nvnSamplerPoolRegisterSampler)fn)(&d->native.sampler, (int)r[1], s);
    }
    if (b->registration_logs++ < 2) fprintf(stderr, "[a32] %s slot %u\n", names[id], r[1]);
    return 1;
}

// Store only guest 32-bit fields in NVNqueueBuilder so copies survive
// stack reuse without native pointers in guest memory.
typedef struct {
    uint32_t device, flags;
    uint32_t cmd_sz, comp_sz, ctl_sz, flush;
    uint32_t mem, mem_sz;
    int32_t priority;
} GuestQueueBuilder;
typedef union {
    NVNqueueBuilder native;
    queue_builder_t fields;
} HostQueueBuilder;
_Static_assert(sizeof(GuestQueueBuilder) <= sizeof(NVNqueueBuilder), "queue builder size");
enum { A32_QUEUE_PRIORITY_NORMAL = 200 };

static int build_native_queue(A32Bindings *b, const GuestQueueBuilder *g, A32Device *dev,
                              void *mem, NVNqueueBuilder *out) {
#define Q_PROC(name) ((NVNT_##name)pool_proc(b, SLOT_##name))
    NVNT_nvnQueueBuilderSetDefaults defaults = Q_PROC(nvnQueueBuilderSetDefaults);
    NVNT_nvnQueueBuilderSetDevice set_device = Q_PROC(nvnQueueBuilderSetDevice);
    NVNT_nvnQueueBuilderSetFlags set_flags = Q_PROC(nvnQueueBuilderSetFlags);
    NVNT_nvnQueueBuilderSetCommandMemorySize set_cmd = Q_PROC(nvnQueueBuilderSetCommandMemorySize);
    NVNT_nvnQueueBuilderSetComputeMemorySize set_comp = Q_PROC(nvnQueueBuilderSetComputeMemorySize);
    NVNT_nvnQueueBuilderSetControlMemorySize set_ctl = Q_PROC(nvnQueueBuilderSetControlMemorySize);
    NVNT_nvnQueueBuilderSetCommandFlushThreshold set_flush = Q_PROC(nvnQueueBuilderSetCommandFlushThreshold);
    NVNT_nvnQueueBuilderSetQueueMemory set_mem = Q_PROC(nvnQueueBuilderSetQueueMemory);
#undef Q_PROC
    if (!defaults || !set_device || !set_flags || !set_cmd || !set_comp ||
        !set_ctl || !set_flush || !set_mem) return 0;
    memset(out, 0, sizeof *out);
    defaults(out);
    set_device(out, dev ? &dev->native : NULL);
    set_flags(out, (int32_t)g->flags);
    set_cmd(out, g->cmd_sz);
    set_comp(out, g->comp_sz);
    set_ctl(out, g->ctl_sz);
    set_flush(out, g->flush);
    set_mem(out, mem, g->mem_sz);
    return 1;
}

static int queue_builder(A32Bindings *b, unsigned id, void *fn, uint32_t *r) {
    int write = id == SLOT_nvnQueueBuilderSetDefaults || id == SLOT_nvnQueueBuilderSetDevice ||
                id == SLOT_nvnQueueBuilderSetFlags || id == SLOT_nvnQueueBuilderSetCommandMemorySize ||
                id == SLOT_nvnQueueBuilderSetComputeMemorySize || id == SLOT_nvnQueueBuilderSetControlMemorySize ||
                id == SLOT_nvnQueueBuilderSetCommandFlushThreshold || id == SLOT_nvnQueueBuilderSetQueueMemory ||
                id == SLOT_nvnQueueBuilderSetQueuePriority;
    void *dst = object(b, r[0], sizeof(GuestQueueBuilder), 4, write);
    if (!dst) return -1;
    GuestQueueBuilder g;
    memcpy(&g, dst, sizeof g);
    switch (id) {
    case SLOT_nvnQueueBuilderSetDefaults: {
        // Defaults preserves the device, matching hle_nvn.c.
        HostQueueBuilder tmp = {0};
        ((NVNT_nvnQueueBuilderSetDefaults)fn)(&tmp.native);
        if (tmp.fields.cmd_sz > UINT32_MAX || tmp.fields.comp_sz > UINT32_MAX ||
            tmp.fields.ctl_sz > UINT32_MAX || tmp.fields.flush > UINT32_MAX) return -1;
        g.flags = tmp.fields.flags;
        g.cmd_sz = (uint32_t)tmp.fields.cmd_sz;
        g.comp_sz = (uint32_t)tmp.fields.comp_sz;
        g.ctl_sz = (uint32_t)tmp.fields.ctl_sz;
        g.flush = (uint32_t)tmp.fields.flush;
        g.mem = 0;
        g.mem_sz = 0;
        g.priority = A32_QUEUE_PRIORITY_NORMAL;
        break;
    }
    case SLOT_nvnQueueBuilderSetDevice:
        if (r[1] && !find_device(b, r[1])) return -1;
        g.device = r[1];
        break;
    case SLOT_nvnQueueBuilderSetFlags: g.flags = r[1]; break;
    case SLOT_nvnQueueBuilderSetCommandMemorySize: g.cmd_sz = r[1]; break;
    case SLOT_nvnQueueBuilderSetComputeMemorySize: g.comp_sz = r[1]; break;
    case SLOT_nvnQueueBuilderSetControlMemorySize: g.ctl_sz = r[1]; break;
    case SLOT_nvnQueueBuilderSetCommandFlushThreshold: g.flush = r[1]; break;
    case SLOT_nvnQueueBuilderSetQueueMemory: g.mem = r[1]; g.mem_sz = r[2]; break;
    case SLOT_nvnQueueBuilderSetQueuePriority: g.priority = (int32_t)r[1]; break;
    case SLOT_nvnQueueBuilderGetQueueMemorySize: {
        if ((uint64_t)g.cmd_sz + g.comp_sz + g.ctl_sz + 4095ull > UINT32_MAX) return -1;
        _Alignas(16) NVNqueueBuilder native;
        if (!build_native_queue(b, &g, NULL, NULL, &native)) return -2;
        size_t need = ((NVNT_nvnQueueBuilderGetQueueMemorySize)fn)(&native);
        if (need > UINT32_MAX) return -1;
        r[0] = (uint32_t)need;
        return 1;
    }
    case SLOT_nvnQueueBuilderGetDevice: r[0] = g.device; return 1;
    case SLOT_nvnQueueBuilderGetFlags: r[0] = g.flags; return 1;
    case SLOT_nvnQueueBuilderGetCommandMemorySize: r[0] = g.cmd_sz; return 1;
    case SLOT_nvnQueueBuilderGetComputeMemorySize: r[0] = g.comp_sz; return 1;
    case SLOT_nvnQueueBuilderGetControlMemorySize: r[0] = g.ctl_sz; return 1;
    case SLOT_nvnQueueBuilderGetCommandFlushThreshold: r[0] = g.flush; return 1;
    case SLOT_nvnQueueBuilderGetMemory: r[0] = g.mem; return 1;
    case SLOT_nvnQueueBuilderGetMemorySize: r[0] = g.mem_sz; return 1;
    case SLOT_nvnQueueBuilderGetQueuePriority: r[0] = (uint32_t)g.priority; return 1;
    default: return -2;
    }
    memcpy(dst, &g, sizeof g);
    return 1;
}

static int init_queue(A32Bindings *b, void *fn, uint32_t *r) {
    GuestQueueBuilder g;
    const void *src = object(b, r[1], sizeof g, 4, 0);
    if (!src || !object(b, r[0], sizeof(NVNqueue), 4, 1) ||
        object_overlaps(b, r[0], sizeof(NVNqueue))) return -1;
    memcpy(&g, src, sizeof g);
    A32Device *dev = find_device(b, g.device);
    if (!dev) return -1;
    if ((uint64_t)g.cmd_sz + g.comp_sz + g.ctl_sz + 4095ull > UINT32_MAX) return -1;
    NVNT_nvnQueueBuilderGetQueueMemorySize get_sz =
        (NVNT_nvnQueueBuilderGetQueueMemorySize)pool_proc(b, SLOT_nvnQueueBuilderGetQueueMemorySize);
    NVNT_nvnQueueFinalize finish = (NVNT_nvnQueueFinalize)pool_proc(b, SLOT_nvnQueueFinalize);
    if (!get_sz || !finish) return -2;
    _Alignas(16) NVNqueueBuilder probe;
    if (!build_native_queue(b, &g, dev, NULL, &probe)) return -2;
    size_t required = get_sz(&probe);
    if (required > UINT32_MAX) return -1;
    void *mem = NULL;
    if (g.mem || g.mem_sz) {
        if (!g.mem || g.mem_sz < required) return -1;
        mem = object(b, g.mem, g.mem_sz, 4, 1);
        if (!mem) return -1;
    }
    if (b->queue_count >= 64) { r[0] = 0; return 1; }
    _Alignas(16) NVNqueueBuilder native;
    if (!build_native_queue(b, &g, dev, mem, &native)) return -2;
    A32Queue *q = calloc(1, sizeof *q);
    if (!q) { r[0] = 0; return 1; }
    if (pthread_mutex_init(&q->submit_mu, NULL)) { free(q); r[0] = 0; return 1; }
    if (pthread_cond_init(&q->submit_turn, NULL)) {
        pthread_mutex_destroy(&q->submit_mu);
        free(q);
        r[0] = 0;
        return 1;
    }
    q->device = dev;
    q->addr = r[0];
    q->mem = g.mem;
    q->mem_sz = g.mem_sz;
    q->finish = finish;
    r[0] = ((NVNT_nvnQueueInitialize)fn)(&q->native, &native);
    if (b->queue_logs++ < 4 || !r[0])
        fprintf(stderr, "[a32] nvnQueueInitialize cmd %u comp %u ctl %u mem %u returned %u\n",
                g.cmd_sz, g.comp_sz, g.ctl_sz, g.mem_sz, r[0]);
    if (!r[0]) {
        pthread_cond_destroy(&q->submit_turn);
        pthread_mutex_destroy(&q->submit_mu);
        free(q);
        return 1;
    }
    q->next = b->queues;
    b->queues = q;
    ++dev->children;
    ++b->queue_count;
    return 1;
}

// Bounded diagnostic history, serialized with recording by gfx_lock. No
// command memory is walked. A reference is a snapshot at Call/Copy time,
// since the guest may later reuse that handle for a different recording.
enum { LIST_BUCKETS = 4096, LIST_WAYS = 4 };
static A32ListRecord *trace_list(A32Bindings *b, uint64_t h, int create) {
    if (!h || !b->diag_lists) return NULL;
    A32ListRecord *base = b->diag_lists + (a32_diag_id(h) % LIST_BUCKETS) * LIST_WAYS;
    A32ListRecord *oldest = base;
    for (unsigned i = 0; i < LIST_WAYS; ++i) {
        if (base[i].handle == h) return &base[i];
        if (base[i].generation < oldest->generation) oldest = &base[i];
    }
    if (!create) return NULL;
    if (oldest->handle) ++b->diag.lists.evictions;
    return oldest;
}

static void trace_end(A32Bindings *b, A32CmdBuf *cmd, uint64_t h) {
    A32ListCounts counts = cmd->diag;
    cmd->diag = (A32ListCounts){0};
    if (!h) { ++b->diag.lists.nulls; return; }
    if (!b->diag_generation++)
        b->diag_lists = calloc(LIST_BUCKETS * LIST_WAYS, sizeof *b->diag_lists);
    A32ListRecord *e = trace_list(b, h, 1);
    if (!e) return; // Diagnostics must never affect a guest handle.
    if (e->handle == h) {
        ++b->diag.lists.reused;
        if (!e->refs && !e->submits) {
            ++b->diag.lists.unreferenced;
            b->diag.lists.unreferenced_draws += e->counts.direct;
        }
    }
    *e = (A32ListRecord){.handle=h, .counts=counts, .generation=b->diag_generation,
                         .present=b->diag_presents + 1};
}

static void trace_refs(A32Bindings *b, A32CmdBuf *parent, const NVNcommandHandle *list, int n) {
    if (b->diag_presents >= A32_DIAG_LIMIT) return;
    A32ListStats *s = &b->diag.lists;
    for (int i = 0; i < n; ++i) {
        A32ListRecord *e = trace_list(b, list[i], 0);
        if (!e) {
            ++s->missed;
            if (parent) ++parent->diag.unknown;
            continue;
        }
        if (parent) {
            ++s->linked;
            ++e->refs;
            ++parent->diag.links;
            parent->diag.nested += e->counts.direct + e->counts.nested;
            parent->diag.unknown += e->counts.unknown;
        } else {
            if (e->submits++) ++s->resubmits;
            s->submitted_direct += e->counts.direct;
            s->submitted_nested += e->counts.nested;
            if (a32_diag_report(b->diag_presents + 1) && s->sampled < 4) {
                ++s->sampled;
                fprintf(stderr, "[a32] submit present=%u list=%08x generation=%u recorded=%u use=%u direct=%llu linked=%u nested=%llu unknown=%u\n",
                        b->diag_presents + 1, a32_diag_id(e->handle), e->generation, e->present,
                        e->submits, (unsigned long long)e->counts.direct, e->counts.links,
                        (unsigned long long)e->counts.nested, e->counts.unknown);
            }
        }
    }
}

// Hybrid 64-bit command handle encoding:
//   tag 1 -> guest-window command memory (O(1), zero RAM, never evicts)
//   tag 2 -> host-lent overflow segment side-table (outside 4 GiB ARM32 window)
static uint64_t encode_cmd_handle(A32Bindings *b, NVNcommandHandle native) {
    if (!native) return 0;
    uintptr_t p = (uintptr_t)native;
    if (b->window) {
        uintptr_t base = (uintptr_t)b->window;
        if (p >= base && p - base < 0x100000000ULL)
            return (1ULL << 32) | (uint32_t)(p - base);
    }
    pthread_mutex_lock(&g_handle_mu);
    for (unsigned i = 0; i < b->cmd_handle_count; ++i) {
        if (b->cmd_handles[i] == native) {
            pthread_mutex_unlock(&g_handle_mu);
            return (2ULL << 32) | i;
        }
    }
    if (b->cmd_handle_count >= 1048576u) {
        pthread_mutex_unlock(&g_handle_mu);
        return 0;
    }
    if (b->cmd_handle_count == b->cmd_handle_cap) {
        unsigned cap = b->cmd_handle_cap ? b->cmd_handle_cap * 2 : 256;
        uint64_t *grown = realloc(b->cmd_handles, (size_t)cap * sizeof *grown);
        if (!grown) {
            pthread_mutex_unlock(&g_handle_mu);
            return 0;
        }
        b->cmd_handles = grown;
        b->cmd_handle_cap = cap;
    }
    unsigned idx = b->cmd_handle_count++;
    b->cmd_handles[idx] = native;
    pthread_mutex_unlock(&g_handle_mu);
    return (2ULL << 32) | idx;
}

static int decode_cmd_handle(A32Bindings *b, uint64_t guest, NVNcommandHandle *out) {
    if (!guest) { *out = 0; return 1; }
    uint32_t tag = (uint32_t)(guest >> 32), val = (uint32_t)guest;
    if (tag == 1) {
        if (!b->window || !object(b, val, 8, 8, 0)) return 0;
        *out = (NVNcommandHandle)(uintptr_t)(b->window + val);
        return 1;
    }
    if (tag == 2) {
        pthread_mutex_lock(&g_handle_mu);
        int ok = val < b->cmd_handle_count;
        if (ok) *out = b->cmd_handles[val];
        pthread_mutex_unlock(&g_handle_mu);
        return ok;
    }
    return 0;
}

static int decode_cmd_list(A32Bindings *b, uint32_t addr, int32_t n,
                           NVNcommandHandle *inline_buf, int32_t inline_cap,
                           NVNcommandHandle **out_list, NVNcommandHandle **out_heap) {
    *out_list = NULL;
    *out_heap = NULL;
    if (n < 0 || n > 65536) return 0;
    if (!n) return 1;
    const uint8_t *src = object(b, addr, (uint32_t)n * 8u, 4, 0);
    if (!src) return 0;
    NVNcommandHandle *dst = n <= inline_cap ? inline_buf : malloc((size_t)n * sizeof *dst);
    if (!dst) return 0;
    for (int32_t i = 0; i < n; ++i) {
        uint64_t tok;
        memcpy(&tok, src + (size_t)i * 8u, sizeof tok);
        if (!decode_cmd_handle(b, tok, &dst[i])) {
            if (dst != inline_buf) free(dst);
            return 0;
        }
    }
    *out_list = dst;
    *out_heap = dst != inline_buf ? dst : NULL;
    return 1;
}

static void queue_take_pending(A32Queue *q, void **fn_out, uint64_t **handles_out, int32_t *count_out) {
    *fn_out = (void *)q->submit_fn;
    *handles_out = (uint64_t *)q->pending;
    *count_out = (int32_t)q->pending_count;
    q->pending = NULL;
    q->pending_count = q->pending_cap = 0;
}

static void queue_flush_sync(A32Queue *q) {
    if (q->pending_count && q->submit_fn)
        q->submit_fn(&q->native, (int)q->pending_count, q->pending);
    q->pending_count = 0;
}

// Present reports only (writer lock held): the longest buffer and program
// address chains show whether the spatial hash still collides.
static void chain_max(const A32Bindings *b, unsigned *buf_max, unsigned *prog_max) {
    *buf_max = *prog_max = 0;
    for (unsigned i = 0; i < A32_HASH_BUCKETS; ++i) {
        unsigned n = 0;
        if (b->buf_addr_buckets)
            for (const A32Buffer *x = b->buf_addr_buckets[i]; x; x = x->addr_next) ++n;
        if (n > *buf_max) *buf_max = n;
        n = 0;
        if (b->program_buckets)
            for (const A32Program *x = b->program_buckets[i]; x; x = x->hash_next) ++n;
        if (n > *prog_max) *prog_max = n;
    }
}

static int queue_call(A32Bindings *b, unsigned id, void *fn, uint32_t *r, A32WaitOp *wait) {
    A32Queue **link = &b->queues;
    while (*link && (*link)->addr != r[0]) link = &(*link)->next;
    A32Queue *q = *link;
    if (!q) return -1;
    switch (id) {
    case SLOT_nvnQueueFinalize:
        if (q->busy) return -1;
        queue_flush_sync(q);
        release_queue(b, link);
        break;
    case SLOT_nvnQueueSetDebugLabel: ((NVNT_nvnQueueSetDebugLabel)fn)(&q->native, NULL); break;
    case SLOT_nvnQueueFlush:
        if (wait && (q->pending_count || q->busy)) {
            queue_take_pending(q, &wait->flush_fn, &wait->flush_handles, &wait->flush_count);
            wait->queue_ticket = ++q->issued;
            ++q->busy;
            wait->kind = A32_WAIT_QUEUE_FLUSH;
            wait->fn = fn;
            wait->obj0 = q;
            return A32_CALL_WAIT;
        }
        queue_flush_sync(q);
        ((NVNT_nvnQueueFlush)fn)(&q->native);
        break;
    case SLOT_nvnQueueResetMemoryUsageCounts:
        ((NVNT_nvnQueueResetMemoryUsageCounts)fn)(&q->native); break;
    case SLOT_nvnQueueFinish:
        if (wait) {
            // Release gfx_lock in runtime.c before flushing and blocking in mtl_finish().
            queue_take_pending(q, &wait->flush_fn, &wait->flush_handles, &wait->flush_count);
            wait->queue_ticket = ++q->issued;
            ++q->busy;
            wait->kind = A32_WAIT_QUEUE_FINISH;
            wait->fn = fn;
            wait->obj0 = q;
            return A32_CALL_WAIT;
        }
        queue_flush_sync(q);
        ((NVNT_nvnQueueFinish)fn)(&q->native);
        break;
    case SLOT_nvnQueueGetError: {
        NVNqueueErrorInfo *info = r[1] ? object(b, r[1], sizeof *info, 1, 1) : NULL;
        if (r[1] && !info) return -1;
        r[0] = ((NVNT_nvnQueueGetError)fn)(&q->native, info);
        break;
    }
    case SLOT_nvnQueueFenceSync: {
        A32Sync *s = find_sync(b, r[1]);
        if (!s) return -1;
        if (wait && (q->pending_count || q->busy)) {
            queue_take_pending(q, &wait->flush_fn, &wait->flush_handles, &wait->flush_count);
            wait->queue_ticket = ++q->issued;
            ++q->busy;
            ++s->busy;
            wait->kind = A32_WAIT_QUEUE_FENCE_SYNC;
            wait->fn = fn;
            wait->obj0 = q;
            wait->obj1 = s;
            wait->arg0 = (int32_t)r[2];
            wait->arg1 = (int32_t)r[3];
            return A32_CALL_WAIT;
        }
        queue_flush_sync(q);
        ((NVNT_nvnQueueFenceSync)fn)(&q->native, &s->native, (NVNsyncCondition)r[2], (int)r[3]);
        break;
    }
    case SLOT_nvnQueueWaitSync: {
        A32Sync *s = find_sync(b, r[1]);
        if (!s) return -1;
        if (wait && (q->pending_count || q->busy)) {
            queue_take_pending(q, &wait->flush_fn, &wait->flush_handles, &wait->flush_count);
            wait->queue_ticket = ++q->issued;
            ++q->busy;
            ++s->busy;
            wait->kind = A32_WAIT_QUEUE_WAIT_SYNC;
            wait->fn = fn;
            wait->obj0 = q;
            wait->obj1 = s;
            return A32_CALL_WAIT;
        }
        queue_flush_sync(q);
        r[0] = ((NVNT_nvnQueueWaitSync)fn)(&q->native, &s->native);
        break;
    }
    case SLOT_nvnQueueAcquireTexture: {
        A32Window *w = find_window(b, r[1]);
        int32_t *out = object(b, r[2], sizeof *out, 4, 1);
        if (!w || !out) return -1;
        if (wait) {
            queue_take_pending(q, &wait->flush_fn, &wait->flush_handles, &wait->flush_count);
            wait->queue_ticket = ++q->issued;
            ++q->busy;
            ++w->busy;
            wait->kind = A32_WAIT_QUEUE_ACQUIRE;
            wait->fn = fn;
            wait->obj0 = q;
            wait->obj1 = w;
            wait->out_addr = r[2];
            return A32_CALL_WAIT;
        }
        queue_flush_sync(q);
        int idx = 0;
        r[0] = ((NVNT_nvnQueueAcquireTexture)fn)(&q->native, &w->native, &idx);
        *out = idx;
        break;
    }
    case SLOT_nvnQueuePresentTexture: {
        A32Window *w = find_window(b, r[1]);
        if (!w || (int32_t)r[2] < 0 || (int32_t)r[2] >= w->ntex) return -1;
        unsigned frame = b->diag_presents < A32_DIAG_LIMIT ? ++b->diag_presents : 0;
        if (wait) wait->diag_present = frame;
        if (a32_diag_report(frame)) {
            const tex_t *screen = (const tex_t *)&w->tex[r[2]]->native;
            A32RecordStats *s = &b->diag;
            fprintf(stderr, "[a32] record through present=%u screen=%llu draws=%u ends=%u calls=%u copies=%u submits=%u handles=%u rt=%u textureBinds=%u programs=%u disable=%u conditional=%u pools=%u find=%u/%.3fms translate=%u/%.3fms virtualHits=%u\n",
                    b->diag_presents, (unsigned long long)screen->serial, s->draws, s->ends, s->calls,
                    s->copies, s->submits, s->handles, s->rt, s->binds, s->programs, s->disable,
                    s->conditional, b->pool_count, s->finds, s->find_ns / 1e6, s->translations,
                    s->translate_ns / 1e6, s->virtual_hits);
            A32ListStats *l = &s->lists;
            unsigned buf_chain, prog_chain;
            chain_max(b, &buf_chain, &prog_chain);
            fprintf(stderr, "[a32] lists through present=%u reused=%u overwrittenUnreferenced=%u unreferencedDraws=%llu nullEnds=%u linked=%u resubmits=%u submittedDirect=%llu submittedNested=%llu traceMiss=%u evicted=%u\n",
                    frame, l->reused, l->unreferenced, (unsigned long long)l->unreferenced_draws,
                    l->nulls, l->linked, l->resubmits, (unsigned long long)l->submitted_direct,
                    (unsigned long long)l->submitted_nested, l->missed, l->evictions);
            fprintf(stderr, "[a32] cmdmem through present=%u cmdAdds=%u ctlAdds=%u cmdUsed=%u(zero=%u) ctlUsed=%u(zero=%u) cmdFree=%u ctlFree=%u zeroSubmits=%u endTag1=%u endTag2=%u cbMut=%u ctlMut=%u initRo=%u initWr=%u finiRo=%u finiWr=%u retired=%u freed=%u pinSkips=%u bufs=%u progs=%u bufChainMax=%u progChainMax=%u\n",
                    frame, s->cmd_mem_adds, s->ctl_mem_adds, s->cmd_used_q, s->cmd_used_zero,
                    s->ctl_used_q, s->ctl_used_zero, s->cmd_free_q, s->ctl_free_q,
                    s->submits_zero, s->end_tag1, s->end_tag2, s->guest_cb_mutated, s->guest_ctl_mutated,
                    s->cmd_init_ro, s->cmd_init_wr, s->cmd_fini_ro, s->cmd_fini_wr,
                    s->cmd_retired, s->cmd_freed, s->cmd_pin_skips,
                    b->buffer_count, b->program_count, buf_chain, prog_chain);
            *s = (A32RecordStats){0};
        }
        if (b->present_logs++ < 2)
            fprintf(stderr, "[a32] nvnQueuePresentTexture idx %d\n", (int32_t)r[2]);
        if (wait && (q->pending_count || q->busy)) {
            queue_take_pending(q, &wait->flush_fn, &wait->flush_handles, &wait->flush_count);
            wait->queue_ticket = ++q->issued;
            ++q->busy;
            ++w->busy;
            wait->kind = A32_WAIT_QUEUE_PRESENT;
            wait->fn = fn;
            wait->obj0 = q;
            wait->obj1 = w;
            wait->arg0 = (int32_t)r[2];
            return A32_CALL_WAIT;
        }
        queue_flush_sync(q);
        ((NVNT_nvnQueuePresentTexture)fn)(&q->native, &w->native, (int32_t)r[2]);
        break;
    }
    case SLOT_nvnQueueSubmitCommands: {
        int32_t n = (int32_t)r[1];
        NVNcommandHandle local[8], *list = NULL, *heap = NULL;
        if (!decode_cmd_list(b, r[2], n, local, 8, &list, &heap)) return -1;
        if (b->diag_presents < A32_DIAG_LIMIT) {
            __atomic_fetch_add(&b->diag.submits, 1u, __ATOMIC_RELAXED);
            __atomic_fetch_add(&b->diag.handles, (unsigned)n, __ATOMIC_RELAXED);
            if (!n) __atomic_fetch_add(&b->diag.submits_zero, 1u, __ATOMIC_RELAXED);
            pthread_mutex_lock(&g_diag_mu);
            trace_refs(b, NULL, list, n);
            if (b->submit_lr_logs < 4) {
                ++b->submit_lr_logs;
                fprintf(stderr, "[a32] submit sample lr=0x%x n=%d first=%08x\n",
                        r[14], n, n > 0 ? a32_diag_id((uint64_t)(uintptr_t)list[0]) : 0u);
            }
            pthread_mutex_unlock(&g_diag_mu);
        }
        if (__atomic_load_n(&b->submit_logs, __ATOMIC_RELAXED) < 2 &&
            __atomic_fetch_add(&b->submit_logs, 1u, __ATOMIC_RELAXED) < 2)
            fprintf(stderr, "[a32] nvnQueueSubmitCommands n %d\n", n);
        if (!n) {
            free(heap);
            break;
        }
        // Writers exclude all submitters. Only concurrent readers need this
        // queue's mutex to append, detach and pin a batch for unlocked replay.
        pthread_mutex_lock(&q->submit_mu);
        uint64_t need = (uint64_t)q->pending_count + (uint32_t)n;
        if (need > q->pending_cap) {
            uint64_t cap = q->pending_cap ? q->pending_cap : 64u;
            while (cap < need) cap *= 2u;
            NVNcommandHandle *grown = cap <= (1u << 20) ? realloc(q->pending, (size_t)cap * sizeof *grown) : NULL;
            if (!grown) {
                pthread_mutex_unlock(&q->submit_mu);
                free(heap);
                return -1;
            }
            q->pending = grown;
            q->pending_cap = (uint32_t)cap;
        }
        memcpy(q->pending + q->pending_count, list, (size_t)n * sizeof *q->pending);
        q->pending_count += (uint32_t)n;
        q->submit_fn = (NVNT_nvnQueueSubmitCommands)fn;
        free(heap);
        if (q->pending_count >= 2048u && wait) {
            queue_take_pending(q, &wait->fn, &wait->heap_handles, &wait->count);
            wait->queue_ticket = ++q->issued;
            ++q->busy;
            wait->kind = A32_WAIT_QUEUE_SUBMIT;
            wait->obj0 = q;
            pthread_mutex_unlock(&q->submit_mu);
            return A32_CALL_WAIT;
        }
        if (q->pending_count >= 2048u) queue_flush_sync(q);
        pthread_mutex_unlock(&q->submit_mu);
        break;
    }
    default: return -2;
    }
    return 1;
}

// Store only guest 32-bit addresses and value-type texture parameters in
// NVNtextureBuilder so copies survive stack reuse with no native pointers.
typedef struct {
    uint32_t device, pool, off, pkg_data;
    nvn_texdesc d;
    uint8_t has_layout, layout[8];
    uint8_t set_swz, stencil;
    uint16_t swz;
    uint32_t gl_name;
} GuestTextureBuilder;
typedef union {
    NVNtextureBuilder native;
    tex_builder_t fields;
} HostTextureBuilder;
_Static_assert(sizeof(GuestTextureBuilder) <= sizeof(NVNtextureBuilder), "texture builder size");

static void sync_tex_builder_to_host(const GuestTextureBuilder *g, A32Device *dev,
                                     A32Pool *pool, const void *pkg, HostTextureBuilder *out) {
    memset(out, 0, sizeof *out);
    out->fields.dev = dev ? &dev->native : NULL;
    out->fields.d = g->d;
    out->fields.pool = pool ? (pool_t *)&pool->native : NULL;
    out->fields.off = (int64_t)(int32_t)g->off;
    out->fields.has_layout = g->has_layout;
    memcpy(out->fields.layout, g->layout, sizeof out->fields.layout);
    out->fields.pkg_data = pkg;
    out->fields.set_swz = g->set_swz & 1u;
    out->fields.stencil = g->stencil & 1u;
    out->fields.swz = g->swz;
    out->fields.gl_name = g->gl_name;
}

static void sync_tex_builder_from_host(const HostTextureBuilder *in, GuestTextureBuilder *g) {
    g->d = in->fields.d;
    g->has_layout = in->fields.has_layout;
    memcpy(g->layout, in->fields.layout, sizeof g->layout);
    g->set_swz = in->fields.set_swz;
    g->stencil = in->fields.stencil;
    g->swz = in->fields.swz;
    g->gl_name = in->fields.gl_name;
}

static int texture_builder(A32Bindings *b, unsigned id, void *fn, uint32_t *r) {
    int write = id == SLOT_nvnTextureBuilderSetDefaults || id == SLOT_nvnTextureBuilderSetDevice ||
                id == SLOT_nvnTextureBuilderSetFlags || id == SLOT_nvnTextureBuilderSetTarget ||
                id == SLOT_nvnTextureBuilderSetWidth || id == SLOT_nvnTextureBuilderSetHeight ||
                id == SLOT_nvnTextureBuilderSetDepth || id == SLOT_nvnTextureBuilderSetSize1D ||
                id == SLOT_nvnTextureBuilderSetSize2D || id == SLOT_nvnTextureBuilderSetSize3D ||
                id == SLOT_nvnTextureBuilderSetLevels || id == SLOT_nvnTextureBuilderSetFormat ||
                id == SLOT_nvnTextureBuilderSetSamples || id == SLOT_nvnTextureBuilderSetStride ||
                id == SLOT_nvnTextureBuilderSetSwizzle || id == SLOT_nvnTextureBuilderSetDepthStencilMode ||
                id == SLOT_nvnTextureBuilderSetStorage || id == SLOT_nvnTextureBuilderSetPackagedTextureLayout ||
                id == SLOT_nvnTextureBuilderSetPackagedTextureData || id == SLOT_nvnTextureBuilderSetGLTextureName;
    void *dst = object(b, r[0], sizeof(GuestTextureBuilder), 4, write);
    if (!dst) return -1;
    GuestTextureBuilder g;
    memcpy(&g, dst, sizeof g);
    HostTextureBuilder tmp = {0};
    if (id != SLOT_nvnTextureBuilderSetDefaults)
        sync_tex_builder_to_host(&g, NULL, NULL, NULL, &tmp);
    switch (id) {
    case SLOT_nvnTextureBuilderSetDefaults:
        // Defaults preserves the device, matching hle_nvn.c.
        ((NVNT_nvnTextureBuilderSetDefaults)fn)(&tmp.native);
        g.pool = g.off = g.pkg_data = 0;
        sync_tex_builder_from_host(&tmp, &g);
        break;
    case SLOT_nvnTextureBuilderSetDevice:
        if (r[1] && !find_device(b, r[1])) return -1;
        g.device = r[1];
        break;
    case SLOT_nvnTextureBuilderSetFlags:
        ((NVNT_nvnTextureBuilderSetFlags)fn)(&tmp.native, (int32_t)r[1]);
        sync_tex_builder_from_host(&tmp, &g);
        break;
    case SLOT_nvnTextureBuilderSetTarget:
        ((NVNT_nvnTextureBuilderSetTarget)fn)(&tmp.native, (NVNtextureTarget)r[1]);
        sync_tex_builder_from_host(&tmp, &g);
        break;
    case SLOT_nvnTextureBuilderSetWidth:
        ((NVNT_nvnTextureBuilderSetWidth)fn)(&tmp.native, (int32_t)r[1]);
        sync_tex_builder_from_host(&tmp, &g);
        break;
    case SLOT_nvnTextureBuilderSetHeight:
        ((NVNT_nvnTextureBuilderSetHeight)fn)(&tmp.native, (int32_t)r[1]);
        sync_tex_builder_from_host(&tmp, &g);
        break;
    case SLOT_nvnTextureBuilderSetDepth:
        ((NVNT_nvnTextureBuilderSetDepth)fn)(&tmp.native, (int32_t)r[1]);
        sync_tex_builder_from_host(&tmp, &g);
        break;
    case SLOT_nvnTextureBuilderSetSize1D:
        ((NVNT_nvnTextureBuilderSetSize1D)fn)(&tmp.native, (int32_t)r[1]);
        sync_tex_builder_from_host(&tmp, &g);
        break;
    case SLOT_nvnTextureBuilderSetSize2D:
        ((NVNT_nvnTextureBuilderSetSize2D)fn)(&tmp.native, (int32_t)r[1], (int32_t)r[2]);
        sync_tex_builder_from_host(&tmp, &g);
        break;
    case SLOT_nvnTextureBuilderSetSize3D:
        ((NVNT_nvnTextureBuilderSetSize3D)fn)(&tmp.native, (int32_t)r[1], (int32_t)r[2], (int32_t)r[3]);
        sync_tex_builder_from_host(&tmp, &g);
        break;
    case SLOT_nvnTextureBuilderSetLevels:
        ((NVNT_nvnTextureBuilderSetLevels)fn)(&tmp.native, (int32_t)r[1]);
        sync_tex_builder_from_host(&tmp, &g);
        break;
    case SLOT_nvnTextureBuilderSetFormat:
        ((NVNT_nvnTextureBuilderSetFormat)fn)(&tmp.native, (NVNformat)r[1]);
        sync_tex_builder_from_host(&tmp, &g);
        break;
    case SLOT_nvnTextureBuilderSetSamples:
        ((NVNT_nvnTextureBuilderSetSamples)fn)(&tmp.native, (int32_t)r[1]);
        sync_tex_builder_from_host(&tmp, &g);
        break;
    case SLOT_nvnTextureBuilderSetStride:
        ((NVNT_nvnTextureBuilderSetStride)fn)(&tmp.native, (ptrdiff_t)(int32_t)r[1]);
        sync_tex_builder_from_host(&tmp, &g);
        break;
    case SLOT_nvnTextureBuilderSetSwizzle: {
        uint32_t alpha;
        if (!stack_u32(b, r, 0, &alpha)) return -1;
        ((NVNT_nvnTextureBuilderSetSwizzle)fn)(&tmp.native, (NVNtextureSwizzle)r[1],
            (NVNtextureSwizzle)r[2], (NVNtextureSwizzle)r[3], (NVNtextureSwizzle)alpha);
        sync_tex_builder_from_host(&tmp, &g);
        break;
    }
    case SLOT_nvnTextureBuilderSetDepthStencilMode:
        ((NVNT_nvnTextureBuilderSetDepthStencilMode)fn)(&tmp.native, (NVNtextureDepthStencilMode)r[1]);
        sync_tex_builder_from_host(&tmp, &g);
        break;
    case SLOT_nvnTextureBuilderSetStorage:
        if ((int32_t)r[2] < 0) return -1;
        g.pool = r[1];
        g.off = r[2];
        break;
    case SLOT_nvnTextureBuilderSetPackagedTextureLayout: {
        const NVNpackagedTextureLayout *l = object(b, r[1], sizeof *l, 1, 0);
        if (!l) return -1;
        ((NVNT_nvnTextureBuilderSetPackagedTextureLayout)fn)(&tmp.native, l);
        sync_tex_builder_from_host(&tmp, &g);
        break;
    }
    case SLOT_nvnTextureBuilderSetPackagedTextureData:
        g.pkg_data = r[1];
        break;
    case SLOT_nvnTextureBuilderSetGLTextureName:
        ((NVNT_nvnTextureBuilderSetGLTextureName)fn)(&tmp.native, r[1]);
        sync_tex_builder_from_host(&tmp, &g);
        break;
    case SLOT_nvnTextureBuilderGetStorageSize: {
        size_t sz = ((NVNT_nvnTextureBuilderGetStorageSize)fn)(&tmp.native);
        if (sz > UINT32_MAX) return -1;
        r[0] = (uint32_t)sz;
        return 1;
    }
    case SLOT_nvnTextureBuilderGetStorageAlignment: {
        size_t al = ((NVNT_nvnTextureBuilderGetStorageAlignment)fn)(&tmp.native);
        if (al > UINT32_MAX) return -1;
        r[0] = (uint32_t)al;
        return 1;
    }
    case SLOT_nvnTextureBuilderGetZCullStorageSize: {
        size_t sz = ((NVNT_nvnTextureBuilderGetZCullStorageSize)fn)(&tmp.native);
        if (sz > UINT32_MAX) return -1;
        r[0] = (uint32_t)sz;
        return 1;
    }
    case SLOT_nvnTextureBuilderGetSparseTileLayout: {
        NVNtextureSparseTileLayout *out = object(b, r[1], sizeof *out, 4, 1);
        if (!out) return -1;
        ((NVNT_nvnTextureBuilderGetSparseTileLayout)fn)(&tmp.native, out);
        return 1;
    }
    case SLOT_nvnTextureBuilderGetStorageClass:
        r[0] = (uint32_t)((NVNT_nvnTextureBuilderGetStorageClass)fn)(&tmp.native);
        return 1;
    case SLOT_nvnTextureBuilderGetRawStorageClass:
        r[0] = (uint32_t)((int (*)(const NVNtextureBuilder *))fn)(&tmp.native);
        return 1;
    case SLOT_nvnTextureBuilderGetDevice: r[0] = g.device; return 1;
    case SLOT_nvnTextureBuilderGetMemoryPool: r[0] = g.pool; return 1;
    case SLOT_nvnTextureBuilderGetMemoryOffset: r[0] = g.off; return 1;
    case SLOT_nvnTextureBuilderGetPackagedTextureData: r[0] = g.pkg_data; return 1;
    case SLOT_nvnTextureBuilderGetFlags: r[0] = g.d.flags; return 1;
    case SLOT_nvnTextureBuilderGetTarget: r[0] = g.d.target; return 1;
    case SLOT_nvnTextureBuilderGetWidth: r[0] = g.d.width; return 1;
    case SLOT_nvnTextureBuilderGetHeight: r[0] = g.d.height; return 1;
    case SLOT_nvnTextureBuilderGetDepth: r[0] = g.d.depth; return 1;
    case SLOT_nvnTextureBuilderGetLevels: r[0] = g.d.levels; return 1;
    case SLOT_nvnTextureBuilderGetFormat: r[0] = g.d.format; return 1;
    case SLOT_nvnTextureBuilderGetSamples: r[0] = g.d.samples; return 1;
    case SLOT_nvnTextureBuilderGetStride: r[0] = g.d.stride; return 1;
    case SLOT_nvnTextureBuilderGetDepthStencilMode:
        r[0] = g.stencil ? NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL : NVN_TEXTURE_DEPTH_STENCIL_MODE_DEPTH;
        return 1;
    case SLOT_nvnTextureBuilderGetGLTextureName: r[0] = g.gl_name; return 1;
    default: return -2;
    }
    memcpy(dst, &g, sizeof g);
    return 1;
}

static int init_texture(A32Bindings *b, void *fn, uint32_t *r) {
    GuestTextureBuilder g;
    const void *src = object(b, r[1], sizeof g, 4, 0);
    uint32_t tsz = texture_guest_bytes(b);
    void *dst = object(b, r[0], tsz, 4, 1);
    if (!src || !dst) return -1;
    memcpy(&g, src, sizeof g);
    A32Device *dev = g.device ? find_device(b, g.device) : NULL;
    A32Pool *pool = g.pool ? find_pool(b, g.pool) : NULL;
    if ((g.device && !dev) || (g.pool && !pool) || (int32_t)g.off < 0) return -1;

    // NVNtexture is a value-copyable POD object (hle_nvn.c). Re-initializing a
    // stack or heap slot must detach any prior non-window texture at that address
    // rather than destroying it, so copies made via memcpy stay valid until
    // finalized by token or released by nvnMemoryPoolFinalize.
    detach_stack_overlaps(b, r[0], tsz);
    if (b->tex_addr_buckets) {
        uint32_t base = r[0] >> 8;
        for (int d = -1; d <= 1; ++d) {
            for (A32Texture *old = b->tex_addr_buckets[block_bucket(base + (uint32_t)d)]; old; ) {
                A32Texture *next = old->addr_next;
                if (overlaps(old->addr, tsz, r[0], tsz)) {
                    if (old->windows) return -1;
                    tex_detach_addr(b, old);
                }
                old = next;
            }
        }
    } else {
        for (A32Texture *old = b->textures; old; old = old->next) {
            if (!old->addr || !overlaps(old->addr, tsz, r[0], tsz)) continue;
            if (old->windows) return -1;
            tex_detach_addr(b, old);
        }
    }
    detach_reused_objects(b, r[0], tsz);
    if (object_overlaps(b, r[0], tsz)) return -1;

    NVNT_nvnTextureFinalize finish = (NVNT_nvnTextureFinalize)pool_proc(b, SLOT_nvnTextureFinalize);
    NVNT_nvnTextureBuilderGetStorageSize get_sz =
        (NVNT_nvnTextureBuilderGetStorageSize)pool_proc(b, SLOT_nvnTextureBuilderGetStorageSize);
    if (!finish || !get_sz) return -2;

    HostTextureBuilder tmp = {0};
    sync_tex_builder_to_host(&g, dev, pool, NULL, &tmp);
    size_t storage_sz = get_sz(&tmp.native);
    if (storage_sz > UINT32_MAX) return -1;
    if (pool && (g.off > pool->bytes || storage_sz > pool->bytes - g.off)) return -1;
    const void *pkg = NULL;
    if (g.pkg_data) {
        if (!storage_sz) return -1;
        pkg = object(b, g.pkg_data, (uint32_t)storage_sz, 1, 0);
        if (!pkg) return -1;
        tmp.fields.pkg_data = pkg;
    }

    if (b->texture_count >= 16384) { r[0] = 0; return 1; }
    A32Texture *t = calloc(1, sizeof *t);
    if (!t) { r[0] = 0; return 1; }
    t->device = dev;
    t->pool = pool;
    t->addr = r[0];
    t->off = g.off;
    t->finish = finish;
    r[0] = ((NVNT_nvnTextureInitialize)fn)(&t->native, &tmp.native);
    if (b->texture_logs++ < 8 || !r[0])
        fprintf(stderr, "[a32] nvnTextureInitialize %ux%ux%u fmt %#x flags %#x returned %u\n",
                g.d.width, g.d.height, g.d.depth, g.d.format, g.d.flags, r[0]);
    if (!r[0]) { free(t); return 1; }
    t->token = ++b->obj_serial;
    GuestTexture gt = {
        .stamp = {A32_MAGIC_TEX, 0, t->token},
        .pool_token = pool ? pool->token : 0,
        .device = g.device,
        .pool = g.pool,
        .off = g.off,
        .gl_name = g.gl_name,
        .d = g.d,
        .has_layout = g.has_layout,
        .set_swz = g.set_swz,
        .stencil = g.stencil,
        .swz = g.swz
    };
    memcpy(gt.layout, g.layout, sizeof gt.layout);
    memset(dst, 0, tsz);
    memcpy(dst, &gt, sizeof gt);
    if (!tex_insert(b, t)) { finish(&t->native); free(t); r[0] = 0; return 1; }
    if (dev) ++dev->children;
    if (pool) ++pool->children;
    ++b->texture_count;
    return 1;
}

static A32Texture *rematerialize_texture(A32Bindings *b, uint32_t addr, uint64_t tok) {
    if (!tok || tok > b->obj_serial || (!b->finalized_tex && !b->cascaded_tex)) return NULL;
    const void *src = object(b, addr, sizeof(GuestTexture), 4, 0);
    if (!src) return NULL;
    GuestTexture gt;
    memcpy(&gt, src, sizeof gt);
    if (gt.stamp.magic != A32_MAGIC_TEX || gt.stamp.token != tok) return NULL;
    A32Device *dev = gt.device ? find_device(b, gt.device) : NULL;
    A32Pool *pool = gt.pool ? find_pool(b, gt.pool) : NULL;
    if ((gt.device && !dev) || (int32_t)gt.off < 0) return NULL;
    if (gt.pool ? (!pool || !gt.pool_token || pool->token != gt.pool_token) : (gt.pool_token != 0))
        return NULL;
    uint32_t tsz = texture_guest_bytes(b);
    if (b->tex_addr_buckets) {
        uint32_t base = addr >> 8;
        for (int d = -1; d <= 1; ++d) {
            for (A32Texture *old = b->tex_addr_buckets[block_bucket(base + (uint32_t)d)]; old; ) {
                A32Texture *next = old->addr_next;
                if (overlaps(old->addr, tsz, addr, tsz)) {
                    if (old->windows) return NULL;
                    tex_detach_addr(b, old);
                }
                old = next;
            }
        }
    } else {
        for (A32Texture *old = b->textures; old; old = old->next) {
            if (!old->addr || !overlaps(old->addr, tsz, addr, tsz)) continue;
            if (old->windows) return NULL;
            tex_detach_addr(b, old);
        }
    }
    NVNT_nvnTextureInitialize init_fn = (NVNT_nvnTextureInitialize)pool_proc(b, SLOT_nvnTextureInitialize);
    NVNT_nvnTextureFinalize finish = (NVNT_nvnTextureFinalize)pool_proc(b, SLOT_nvnTextureFinalize);
    NVNT_nvnTextureBuilderGetStorageSize get_sz =
        (NVNT_nvnTextureBuilderGetStorageSize)pool_proc(b, SLOT_nvnTextureBuilderGetStorageSize);
    if (!init_fn || !finish || !get_sz) return NULL;
    GuestTextureBuilder g = {
        .device = gt.device, .pool = gt.pool, .off = gt.off, .pkg_data = 0,
        .d = gt.d, .has_layout = gt.has_layout, .set_swz = gt.set_swz,
        .stencil = gt.stencil, .swz = gt.swz, .gl_name = gt.gl_name
    };
    memcpy(g.layout, gt.layout, sizeof g.layout);
    HostTextureBuilder tmp = {0};
    sync_tex_builder_to_host(&g, dev, pool, NULL, &tmp);
    size_t storage_sz = get_sz(&tmp.native);
    if (storage_sz > UINT32_MAX) return NULL;
    if (pool && (gt.off > pool->bytes || storage_sz > pool->bytes - gt.off)) return NULL;
    if (b->texture_count >= 16384) return NULL;
    A32Texture *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->device = dev;
    t->pool = pool;
    t->addr = addr;
    t->off = gt.off;
    t->finish = finish;
    if (!init_fn(&t->native, &tmp.native)) { free(t); return NULL; }
    t->token = tok;
    if (!tex_insert(b, t)) { finish(&t->native); free(t); return NULL; }
    if (dev) ++dev->children;
    if (pool) ++pool->children;
    ++b->texture_count;
    if (b->tex_remat_logs++ < 8)
        fprintf(stderr, "[a32] texture 0x%x rematerialized tok=%llu (%ux%u fmt=%#x pool=0x%x)\n",
                addr, (unsigned long long)tok, gt.d.width, gt.d.height, gt.d.format, gt.pool);
    return t;
}

static int texture_call(A32Bindings *b, unsigned id, void *fn, uint32_t *r, A32WaitOp *wait) {
    if (id == SLOT_nvnTextureFinalize) {
        uint64_t tok = 0;
        int stamped = read_stamp_full(b, r[0], A32_MAGIC_TEX, &tok);
        A32Texture *t = NULL;
        if (stamped) {
            if (!tok) { stamp_guest(b, r[0], 0, 0); return 1; }
            t = find_texture_by_token(b, tok);
        } else {
            t = find_texture_by_addr(b, r[0]);
        }
        if (!t) {
            if (stamped && (b->cascaded_tex || b->finalized_tex) && tok <= b->obj_serial) {
                stamp_guest(b, r[0], 0, 0);
                return 1;
            }
            return -1;
        }
        if (t->windows) return -1;
        stamp_guest(b, r[0], 0, 0);
        // Mirror vka_texown.h: finalizing a copy while the owner still holds the token ends nothing.
        if (t->addr && t->addr != r[0] &&
            read_stamp(b, t->addr, A32_MAGIC_TEX) == t->token) {
            if (b->tex_copy_logs++ < 8)
                fprintf(stderr, "[a32] nvnTextureFinalize copy 0x%x ignored (owner 0x%x holds tok=%llu)\n",
                        r[0], t->addr, (unsigned long long)t->token);
            return 1;
        }
        ++b->finalized_tex;
        release_texture_ptr(b, t);
        return 1;
    }
    if (id == SLOT_nvnTextureCompare) {
        uint32_t tsz = texture_guest_bytes(b);
        const void *g0 = object(b, r[0], tsz, 4, 0), *g1 = object(b, r[1], tsz, 4, 0);
        if (!g0 || !g1) return -1;
        A32Texture *t0 = find_texture(b, r[0], wait), *t1 = find_texture(b, r[1], wait);
        if (wait && wait->retry_writer) return A32_CALL_RETRY_WRLOCK;
        if (t0 && t1) r[0] = ((NVNT_nvnTextureCompare)fn)(&t0->native, &t1->native);
        else if (t0 || t1) r[0] = 0;
        else r[0] = memcmp(g0, g1, tsz) == 0;
        return 1;
    }
    A32Texture *t = find_texture(b, r[0], wait);
    if (wait && wait->retry_writer) return A32_CALL_RETRY_WRLOCK;
    if (!t && id == SLOT_nvnTextureSetDebugLabel) {
        // As for buffers (buffer_call): a texture released with its pool, or already finalized,
        // can have its label cleared before its own Finalize; a no-op.
        uint64_t tok = 0;
        if (read_stamp_full(b, r[0], A32_MAGIC_TEX, &tok) &&
            (!tok || ((b->cascaded_tex || b->finalized_tex) && tok <= b->obj_serial)))
            return 1;
    }
    if (!r[0] && id == SLOT_nvnTextureGetFlags) return 1;   // cleared texture slot: no flags
    if (!t) return -1;
    NVNtexture *tex = &t->native;
    switch (id) {
    case SLOT_nvnTextureSetDebugLabel: ((NVNT_nvnTextureSetDebugLabel)fn)(tex, NULL); break;
    case SLOT_nvnTextureGetFlags: r[0] = (uint32_t)((NVNT_nvnTextureGetFlags)fn)(tex); break;
    case SLOT_nvnTextureGetTarget: r[0] = (uint32_t)((NVNT_nvnTextureGetTarget)fn)(tex); break;
    case SLOT_nvnTextureGetWidth: r[0] = (uint32_t)((NVNT_nvnTextureGetWidth)fn)(tex); break;
    case SLOT_nvnTextureGetHeight: r[0] = (uint32_t)((NVNT_nvnTextureGetHeight)fn)(tex); break;
    case SLOT_nvnTextureGetDepth: r[0] = (uint32_t)((NVNT_nvnTextureGetDepth)fn)(tex); break;
    case SLOT_nvnTextureGetLevels: r[0] = (uint32_t)((NVNT_nvnTextureGetLevels)fn)(tex); break;
    case SLOT_nvnTextureGetFormat: r[0] = (uint32_t)((NVNT_nvnTextureGetFormat)fn)(tex); break;
    case SLOT_nvnTextureGetSamples: r[0] = (uint32_t)((NVNT_nvnTextureGetSamples)fn)(tex); break;
    case SLOT_nvnTextureGetStride: r[0] = (uint32_t)((NVNT_nvnTextureGetStride)fn)(tex); break;
    case SLOT_nvnTextureGetStorageSize: r[0] = (uint32_t)((NVNT_nvnTextureGetStorageSize)fn)(tex); break;
    case SLOT_nvnTextureGetZCullStorageSize: {
        size_t sz = ((NVNT_nvnTextureGetZCullStorageSize)fn)(tex);
        if (sz > UINT32_MAX) return -1;
        r[0] = (uint32_t)sz;
        break;
    }
    case SLOT_nvnTextureGetDepthStencilMode:
        r[0] = (uint32_t)((NVNT_nvnTextureGetDepthStencilMode)fn)(tex); break;
    case SLOT_nvnTextureGetStorageClass:
        r[0] = (uint32_t)((NVNT_nvnTextureGetStorageClass)fn)(tex); break;
    case SLOT_nvnTextureGetRawStorageClass:
        r[0] = (uint32_t)((int (*)(const NVNtexture *))fn)(tex); break;
    case SLOT_nvnTextureGetMemoryPool: r[0] = t->pool ? t->pool->addr : 0; break;
    case SLOT_nvnTextureGetMemoryOffset: r[0] = t->off; break;
    case SLOT_nvnTextureGetTextureAddress: {
        uint64_t addr = ((NVNT_nvnTextureGetTextureAddress)fn)(tex);
        uint64_t g = 0;
        if (addr && t->pool) g = (t->pool->is_virtual ? t->pool->vgpu_base : (uint64_t)t->pool->storage) + t->off;
        r[0] = (uint32_t)g;
        r[1] = (uint32_t)(g >> 32);
        break;
    }
    case SLOT_nvnTextureGetSparseTileLayout: {
        NVNtextureSparseTileLayout *out = object(b, r[1], sizeof *out, 4, 1);
        if (!out) return -1;
        ((NVNT_nvnTextureGetSparseTileLayout)fn)(tex, out);
        break;
    }
    case SLOT_nvnTextureGetSwizzle: {
        uint32_t a_addr;
        if (!stack_u32(b, r, 0, &a_addr)) return -1;
        NVNtextureSwizzle *sr = r[1] ? object(b, r[1], 4, 4, 1) : NULL;
        NVNtextureSwizzle *sg = r[2] ? object(b, r[2], 4, 4, 1) : NULL;
        NVNtextureSwizzle *sb = r[3] ? object(b, r[3], 4, 4, 1) : NULL;
        NVNtextureSwizzle *sa = a_addr ? object(b, a_addr, 4, 4, 1) : NULL;
        if ((r[1] && !sr) || (r[2] && !sg) || (r[3] && !sb) || (a_addr && !sa)) return -1;
        ((NVNT_nvnTextureGetSwizzle)fn)(tex, sr, sg, sb, sa);
        break;
    }
    case SLOT_nvnTextureGetViewOffset: {
        const NVNtextureView *v = r[1] ? object(b, r[1], sizeof(view_t), 4, 0) : NULL;
        if (r[1] && !v) return -1;
        ptrdiff_t off = ((NVNT_nvnTextureGetViewOffset)fn)(tex, v);
        if (off < 0 || (uint64_t)off > UINT32_MAX) return -1;
        r[0] = (uint32_t)off;
        break;
    }
    case SLOT_nvnTextureFlushTexels:
    case SLOT_nvnTextureInvalidateTexels: {
        const NVNtextureView *v = r[1] ? object(b, r[1], sizeof(view_t), 4, 0) : NULL;
        const NVNcopyRegion *reg = r[2] ? object(b, r[2], sizeof *reg, 4, 0) : NULL;
        if ((r[1] && !v) || (r[2] && !reg)) return -1;
        if (id == SLOT_nvnTextureFlushTexels) ((NVNT_nvnTextureFlushTexels)fn)(tex, v, reg);
        else ((NVNT_nvnTextureInvalidateTexels)fn)(tex, v, reg);
        break;
    }
    case SLOT_nvnTextureWriteTexels:
    case SLOT_nvnTextureWriteTexelsStrided:
    case SLOT_nvnTextureReadTexels:
    case SLOT_nvnTextureReadTexelsStrided: {
        int is_read = id == SLOT_nvnTextureReadTexels || id == SLOT_nvnTextureReadTexelsStrided;
        int strided = id == SLOT_nvnTextureWriteTexelsStrided || id == SLOT_nvnTextureReadTexelsStrided;
        const NVNtextureView *v = r[1] ? object(b, r[1], sizeof(view_t), 4, 0) : NULL;
        const NVNcopyRegion *reg = object(b, r[2], sizeof *reg, 4, 0);
        void *data = object(b, r[3], 1, 1, is_read);
        if ((r[1] && !v) || !reg || !data) return -1;
        if (strided) {
            uint32_t row = 0, img = 0;
            if (!stack_u32(b, r, 0, &row) || !stack_u32(b, r, 4, &img)) return -1;
            if (is_read)
                ((NVNT_nvnTextureReadTexelsStrided)fn)(tex, v, reg, data, (ptrdiff_t)(int32_t)row, (ptrdiff_t)(int32_t)img);
            else
                ((NVNT_nvnTextureWriteTexelsStrided)fn)(tex, v, reg, data, (ptrdiff_t)(int32_t)row, (ptrdiff_t)(int32_t)img);
        } else {
            if (is_read) ((NVNT_nvnTextureReadTexels)fn)(tex, v, reg, data);
            else ((NVNT_nvnTextureWriteTexels)fn)(tex, v, reg, data);
        }
        break;
    }
    default: return -2;
    }
    return 1;
}

static int texture_view_call(A32Bindings *b, unsigned id, void *fn, uint32_t *r) {
    int write = id == SLOT_nvnTextureViewSetDefaults || id == SLOT_nvnTextureViewSetLevels ||
                id == SLOT_nvnTextureViewSetLayers || id == SLOT_nvnTextureViewSetFormat ||
                id == SLOT_nvnTextureViewSetTarget || id == SLOT_nvnTextureViewSetDepthStencilMode ||
                id == SLOT_nvnTextureViewSetSwizzle;
    NVNtextureView *v = object(b, r[0], sizeof(view_t), 4, write);
    if (!v) return -1;
    switch (id) {
    case SLOT_nvnTextureViewSetDefaults: ((NVNT_nvnTextureViewSetDefaults)fn)(v); break;
    case SLOT_nvnTextureViewSetLevels:
        ((NVNT_nvnTextureViewSetLevels)fn)(v, (int32_t)r[1], (int32_t)r[2]); break;
    case SLOT_nvnTextureViewSetLayers:
        ((NVNT_nvnTextureViewSetLayers)fn)(v, (int32_t)r[1], (int32_t)r[2]); break;
    case SLOT_nvnTextureViewSetFormat:
        ((NVNT_nvnTextureViewSetFormat)fn)(v, (NVNformat)r[1]); break;
    case SLOT_nvnTextureViewSetTarget:
        ((NVNT_nvnTextureViewSetTarget)fn)(v, (NVNtextureTarget)r[1]); break;
    case SLOT_nvnTextureViewSetDepthStencilMode:
        ((NVNT_nvnTextureViewSetDepthStencilMode)fn)(v, (NVNtextureDepthStencilMode)r[1]); break;
    case SLOT_nvnTextureViewSetSwizzle: {
        uint32_t alpha;
        if (!stack_u32(b, r, 0, &alpha)) return -1;
        ((NVNT_nvnTextureViewSetSwizzle)fn)(v, (NVNtextureSwizzle)r[1], (NVNtextureSwizzle)r[2],
                                            (NVNtextureSwizzle)r[3], (NVNtextureSwizzle)alpha);
        break;
    }
    case SLOT_nvnTextureViewGetLevels:
    case SLOT_nvnTextureViewGetLayers: {
        int *a = object(b, r[1], 4, 4, 1), *n = object(b, r[2], 4, 4, 1);
        if (!a || !n) return -1;
        r[0] = id == SLOT_nvnTextureViewGetLevels ? ((NVNT_nvnTextureViewGetLevels)fn)(v, a, n)
                                                  : ((NVNT_nvnTextureViewGetLayers)fn)(v, a, n);
        break;
    }
    case SLOT_nvnTextureViewGetFormat: {
        NVNformat *out = r[1] ? object(b, r[1], 4, 4, 1) : NULL;
        if (r[1] && !out) return -1;
        r[0] = ((NVNT_nvnTextureViewGetFormat)fn)(v, out);
        break;
    }
    case SLOT_nvnTextureViewGetTarget: {
        NVNtextureTarget *out = object(b, r[1], 4, 4, 1);
        if (!out) return -1;
        r[0] = ((NVNT_nvnTextureViewGetTarget)fn)(v, out);
        break;
    }
    case SLOT_nvnTextureViewGetDepthStencilMode: {
        NVNtextureDepthStencilMode *out = r[1] ? object(b, r[1], 4, 4, 1) : NULL;
        if (r[1] && !out) return -1;
        r[0] = ((NVNT_nvnTextureViewGetDepthStencilMode)fn)(v, out);
        break;
    }
    case SLOT_nvnTextureViewGetSwizzle: {
        uint32_t a_addr;
        if (!stack_u32(b, r, 0, &a_addr)) return -1;
        NVNtextureSwizzle *sr = r[1] ? object(b, r[1], 4, 4, 1) : NULL;
        NVNtextureSwizzle *sg = r[2] ? object(b, r[2], 4, 4, 1) : NULL;
        NVNtextureSwizzle *sb = r[3] ? object(b, r[3], 4, 4, 1) : NULL;
        NVNtextureSwizzle *sa = a_addr ? object(b, a_addr, 4, 4, 1) : NULL;
        if ((r[1] && !sr) || (r[2] && !sg) || (r[3] && !sb) || (a_addr && !sa)) return -1;
        r[0] = ((NVNT_nvnTextureViewGetSwizzle)fn)(v, sr, sg, sb, sa);
        break;
    }
    default: return -2;
    }
    return 1;
}

static int register_texture(A32Bindings *b, unsigned id, void *fn, uint32_t *r) {
    A32Descriptor *d = b->descriptors;
    while (d && d->addr != r[0]) d = d->next;
    if (!d || d->sampler || r[1] >= d->count) return -1;
    A32Texture *t = find_texture(b, r[2], NULL);
    const NVNtextureView *v = r[3] ? object(b, r[3], sizeof(view_t), 4, 0) : NULL;
    // A null texture clears the descriptor. A nonzero address must still resolve.
    if ((r[2] && !t) || (r[3] && !v)) return -1;
    const NVNtexture *texture = t ? &t->native : NULL;
    if (id == SLOT_nvnTexturePoolRegisterImage)
        ((NVNT_nvnTexturePoolRegisterImage)fn)(&d->native.texture, (int)r[1], texture, v);
    else ((NVNT_nvnTexturePoolRegisterTexture)fn)(&d->native.texture, (int)r[1], texture, v);
    if (b->registration_logs++ < 4) fprintf(stderr, "[a32] %s slot %u\n", names[id], r[1]);
    return 1;
}

typedef struct {
    uint32_t device, native;
    int32_t ntex, interval;
    uint32_t tex[4];
} GuestWindowBuilder;
_Static_assert(sizeof(GuestWindowBuilder) <= sizeof(NVNwindowBuilder), "window builder size");

static int window_builder(A32Bindings *b, unsigned id, uint32_t *r) {
    int write = id == SLOT_nvnWindowBuilderSetDefaults || id == SLOT_nvnWindowBuilderSetDevice ||
                id == SLOT_nvnWindowBuilderSetNativeWindow || id == SLOT_nvnWindowBuilderSetTextures ||
                id == SLOT_nvnWindowBuilderSetPresentInterval || id == SLOT_nvnWindowBuilderSetNumActiveTextures;
    void *dst = object(b, r[0], sizeof(GuestWindowBuilder), 4, write);
    if (!dst) return -1;
    GuestWindowBuilder g;
    memcpy(&g, dst, sizeof g);
    switch (id) {
    case SLOT_nvnWindowBuilderSetDefaults: {
        uint32_t dev = g.device;
        g = (GuestWindowBuilder){.device = dev, .interval = 1};
        break;
    }
    case SLOT_nvnWindowBuilderSetDevice:
        if (r[1] && !find_device(b, r[1])) return -1;
        g.device = r[1];
        break;
    case SLOT_nvnWindowBuilderSetNativeWindow:
        if (r[1] && (r[1] != A32_VI_WINDOW_TOKEN || !b->native_window)) return -1;
        g.native = r[1];
        break;
    case SLOT_nvnWindowBuilderSetTextures: {
        int32_t n = (int32_t)r[1];
        if (n < 0 || n > 4) return -1;
        memset(g.tex, 0, sizeof g.tex);
        if (n > 0) {
            const uint8_t *arr = object(b, r[2], (uint32_t)n * 4u, 4, 0);
            if (!arr) return -1;
            for (int32_t i = 0; i < n; ++i) g.tex[i] = rd(arr + 4 * i);
        }
        g.ntex = n;
        break;
    }
    case SLOT_nvnWindowBuilderSetPresentInterval: g.interval = (int32_t)r[1]; break;
    case SLOT_nvnWindowBuilderSetNumActiveTextures: return 1;
    case SLOT_nvnWindowBuilderGetDevice: r[0] = g.device; return 1;
    case SLOT_nvnWindowBuilderGetNativeWindow: r[0] = g.native; return 1;
    case SLOT_nvnWindowBuilderGetPresentInterval: r[0] = (uint32_t)g.interval; return 1;
    case SLOT_nvnWindowBuilderGetNumTextures: r[0] = (uint32_t)g.ntex; return 1;
    case SLOT_nvnWindowBuilderGetTexture:
        if ((int32_t)r[1] < 0 || (int32_t)r[1] >= g.ntex) return -1;
        r[0] = g.tex[r[1]];
        return 1;
    default: return -2;
    }
    memcpy(dst, &g, sizeof g);
    return 1;
}

static int init_window(A32Bindings *b, void *fn, uint32_t *r) {
    GuestWindowBuilder g;
    const void *src = object(b, r[1], sizeof g, 4, 0);
    if (!src || !object(b, r[0], sizeof(NVNwindow), 4, 1) ||
        object_overlaps(b, r[0], sizeof(NVNwindow))) return -1;
    memcpy(&g, src, sizeof g);
    A32Device *dev = find_device(b, g.device);
    if (!dev || g.ntex <= 0 || g.ntex > 4) return -1;
    void *native_win = NULL;
    if (g.native) {
        if (g.native != A32_VI_WINDOW_TOKEN || !b->native_window) return -1;
        native_win = b->native_window;
    }
    A32Texture *tex[4] = {0};
    NVNtexture *ptrs[4] = {0};
    for (int i = 0; i < g.ntex; ++i) {
        tex[i] = find_texture(b, g.tex[i], NULL);
        if (!tex[i]) return -1;
        ptrs[i] = &tex[i]->native;
    }
    if (b->window_count >= 16) { r[0] = 0; return 1; }
#define W_PROC(name) ((NVNT_##name)pool_proc(b, SLOT_##name))
    NVNT_nvnWindowBuilderSetDefaults defaults = W_PROC(nvnWindowBuilderSetDefaults);
    NVNT_nvnWindowBuilderSetDevice set_dev = W_PROC(nvnWindowBuilderSetDevice);
    NVNT_nvnWindowBuilderSetNativeWindow set_win = W_PROC(nvnWindowBuilderSetNativeWindow);
    NVNT_nvnWindowBuilderSetTextures set_tex = W_PROC(nvnWindowBuilderSetTextures);
    NVNT_nvnWindowBuilderSetPresentInterval set_itv = W_PROC(nvnWindowBuilderSetPresentInterval);
    NVNT_nvnWindowFinalize finish = W_PROC(nvnWindowFinalize);
#undef W_PROC
    if (!defaults || !set_dev || !set_win || !set_tex || !set_itv || !finish) return -2;
    _Alignas(16) NVNwindowBuilder native_b = {0};
    defaults(&native_b);
    set_dev(&native_b, &dev->native);
    set_win(&native_b, native_win);
    set_tex(&native_b, g.ntex, ptrs);
    set_itv(&native_b, g.interval);
    A32Window *w = calloc(1, sizeof *w);
    if (!w) { r[0] = 0; return 1; }
    w->device = dev;
    w->ntex = g.ntex;
    for (int i = 0; i < g.ntex; ++i) w->tex[i] = tex[i];
    w->addr = r[0];
    w->native_token = g.native;
    w->finish = finish;
    r[0] = ((NVNT_nvnWindowInitialize)fn)(&w->native, &native_b);
    if (b->window_logs++ < 4 || !r[0])
        fprintf(stderr, "[a32] nvnWindowInitialize ntex %d interval %d returned %u\n",
                g.ntex, g.interval, r[0]);
    if (!r[0]) { free(w); return 1; }
    w->next = b->windows;
    b->windows = w;
    ++dev->children;
    for (int i = 0; i < g.ntex; ++i) ++tex[i]->windows;
    ++b->window_count;
    return 1;
}

static int window_call(A32Bindings *b, unsigned id, void *fn, uint32_t *r, A32WaitOp *wait) {
    A32Window **link = &b->windows;
    while (*link && (*link)->addr != r[0]) link = &(*link)->next;
    A32Window *w = *link;
    if (!w) return -1;
    switch (id) {
    case SLOT_nvnWindowFinalize:
        if (w->busy) return -1;
        release_window(b, link);
        break;
    case SLOT_nvnWindowSetDebugLabel: ((NVNT_nvnWindowSetDebugLabel)fn)(&w->native, NULL); break;
    case SLOT_nvnWindowGetPresentInterval:
        r[0] = (uint32_t)((NVNT_nvnWindowGetPresentInterval)fn)(&w->native); break;
    case SLOT_nvnWindowSetPresentInterval:
        ((NVNT_nvnWindowSetPresentInterval)fn)(&w->native, (int32_t)r[1]); break;
    case SLOT_nvnWindowSetCrop: {
        uint32_t h;
        if (!stack_u32(b, r, 0, &h)) return -1;
        ((NVNT_nvnWindowSetCrop)fn)(&w->native, (int32_t)r[1], (int32_t)r[2],
                                    (int32_t)r[3], (int32_t)h);
        break;
    }
    case SLOT_nvnWindowGetCrop: {
        NVNrectangle *out = object(b, r[1], sizeof *out, 4, 1);
        if (!out) return -1;
        ((NVNT_nvnWindowGetCrop)fn)(&w->native, out);
        break;
    }
    case SLOT_nvnWindowGetNativeWindow: r[0] = w->native_token; break;
    case SLOT_nvnWindowGetNumTextures: r[0] = (uint32_t)w->ntex; break;
    case SLOT_nvnWindowSetNumActiveTextures:
        ((void (*)(NVNwindow *, int))fn)(&w->native, (int32_t)r[1]); break;
    case SLOT_nvnWindowAcquireTexture: {
        A32Sync *s = r[1] ? find_sync(b, r[1]) : NULL;
        int32_t *out = object(b, r[2], sizeof *out, 4, 1);
        if ((r[1] && !s) || !out) return -1;
        if (wait) {
            ++w->busy;
            if (s) ++s->busy;
            *wait = (A32WaitOp){.kind = A32_WAIT_WINDOW_ACQUIRE, .fn = fn, .obj0 = w, .obj1 = s, .out_addr = r[2]};
            return A32_CALL_WAIT;
        }
        int idx = 0;
        r[0] = ((NVNT_nvnWindowAcquireTexture)fn)(&w->native, s ? &s->native : NULL, &idx);
        *out = idx;
        break;
    }
    default: return -2;
    }
    return 1;
}

static int init_sync(A32Bindings *b, void *fn, uint32_t *r) {
    A32Device *dev = find_device(b, r[1]);
    if (!dev || !object(b, r[0], sizeof(NVNsync), 4, 1)) return -1;
    detach_stack_overlaps(b, r[0], sizeof(NVNsync));
    A32Sync **existing = &b->syncs;
    while (*existing && (*existing)->addr != r[0]) existing = &(*existing)->next;
    if (*existing && (*existing)->busy) return -1;
    if (object_overlaps_except(b, r[0], sizeof(NVNsync), *existing)) return -1;
    if (!*existing && b->sync_count >= 16384) { r[0] = 0; return 1; }
    NVNT_nvnSyncFinalize finish = (NVNT_nvnSyncFinalize)pool_proc(b, SLOT_nvnSyncFinalize);
    if (!finish) return -2;
    A32Sync *s = calloc(1, sizeof *s);
    if (!s) { r[0] = 0; return 1; }
    s->device = dev;
    s->addr = r[0];
    s->finish = finish;
    r[0] = ((NVNT_nvnSyncInitialize)fn)(&s->native, &dev->native);
    if (b->sync_logs++ < 4 || !r[0])
        fprintf(stderr, "[a32] nvnSyncInitialize returned %u\n", r[0]);
    if (!r[0]) { free(s); return 1; }
    if (*existing) release_sync(b, existing);
    s->token = ++b->obj_serial;
    stamp_guest(b, s->addr, A32_MAGIC_SYN, s->token);
    s->next = b->syncs;
    b->syncs = s;
    ++dev->children;
    ++b->sync_count;
    return 1;
}

static int sync_call(A32Bindings *b, unsigned id, void *fn, uint32_t *r, A32WaitOp *wait) {
    if (id == SLOT_nvnSyncFinalize) {
        uint64_t tok = read_stamp(b, r[0], A32_MAGIC_SYN);
        A32Sync **link = &b->syncs;
        while (*link && (*link)->addr != r[0] && (!tok || (*link)->token != tok)) link = &(*link)->next;
        if (!*link || (*link)->busy) return -1;
        stamp_guest(b, r[0], 0, 0);
        if ((*link)->addr && (*link)->addr != r[0]) stamp_guest(b, (*link)->addr, 0, 0);
        release_sync(b, link);
        return 1;
    }
    A32Sync *s = find_sync(b, r[0]);
    if (!s) return -1;
    switch (id) {
    case SLOT_nvnSyncSetDebugLabel: ((NVNT_nvnSyncSetDebugLabel)fn)(&s->native, NULL); break;
    case SLOT_nvnSyncWait: {
        // AAPCS32 aligns the 64-bit timeout to an even register pair (r2:r3), skipping r1.
        uint64_t timeout = ((uint64_t)r[3] << 32) | r[2];
        if (wait) {
            *wait = (A32WaitOp){.kind = A32_WAIT_SYNC, .fn = fn, .timeout = timeout};
            memcpy(wait->sync_snap, &s->native, sizeof s->native);
            return A32_CALL_WAIT;
        }
        r[0] = ((NVNT_nvnSyncWait)fn)(&s->native, timeout);
        break;
    }
    default: return -2;
    }
    return 1;
}

void a32_exec_wait(const A32WaitOp *wait, uint32_t *result, int32_t *out_idx) {
    *result = 0;
    *out_idx = 0;
    // Detachment order is the queue order. Never hold a graphics lock or
    // the append mutex while executing a native submit or a blocking wait.
    A32Queue *ordered = wait->queue_ticket ? wait->obj0 : NULL;
    if (ordered) {
        pthread_mutex_lock(&ordered->submit_mu);
        while (ordered->completed + 1 != wait->queue_ticket)
            pthread_cond_wait(&ordered->submit_turn, &ordered->submit_mu);
        pthread_mutex_unlock(&ordered->submit_mu);
    }
    if (wait->flush_count > 0 && wait->flush_fn)
        ((NVNT_nvnQueueSubmitCommands)wait->flush_fn)(
            &((A32Queue *)wait->obj0)->native, wait->flush_count, (const NVNcommandHandle *)wait->flush_handles);
    switch (wait->kind) {
    case A32_WAIT_QUEUE_FLUSH:
        ((NVNT_nvnQueueFlush)wait->fn)(&((A32Queue *)wait->obj0)->native);
        break;
    case A32_WAIT_QUEUE_FINISH:
        ((NVNT_nvnQueueFinish)wait->fn)(&((A32Queue *)wait->obj0)->native);
        break;
    case A32_WAIT_QUEUE_SUBMIT: {
        A32Queue *q = (A32Queue *)wait->obj0;
        const NVNcommandHandle *h = wait->count ? (wait->heap_handles ? wait->heap_handles : wait->small_handles) : NULL;
        ((NVNT_nvnQueueSubmitCommands)wait->fn)(&q->native, wait->count, h);
        break;
    }
    case A32_WAIT_QUEUE_FENCE_SYNC:
        ((NVNT_nvnQueueFenceSync)wait->fn)(&((A32Queue *)wait->obj0)->native,
                                           &((A32Sync *)wait->obj1)->native,
                                           (NVNsyncCondition)wait->arg0, (int)wait->arg1);
        break;
    case A32_WAIT_QUEUE_WAIT_SYNC:
        *result = ((NVNT_nvnQueueWaitSync)wait->fn)(&((A32Queue *)wait->obj0)->native,
                                                    &((A32Sync *)wait->obj1)->native);
        break;
    case A32_WAIT_QUEUE_PRESENT:
        ((NVNT_nvnQueuePresentTexture)wait->fn)(&((A32Queue *)wait->obj0)->native,
                                                &((A32Window *)wait->obj1)->native,
                                                wait->arg0);
        break;
    case A32_WAIT_SYNC:
        *result = ((NVNT_nvnSyncWait)wait->fn)((const NVNsync *)wait->sync_snap, wait->timeout);
        break;
    case A32_WAIT_WINDOW_ACQUIRE: {
        A32Window *w = (A32Window *)wait->obj0;
        A32Sync *s = (A32Sync *)wait->obj1;
        int idx = 0;
        *result = ((NVNT_nvnWindowAcquireTexture)wait->fn)(&w->native, s ? &s->native : NULL, &idx);
        *out_idx = idx;
        break;
    }
    case A32_WAIT_QUEUE_ACQUIRE: {
        A32Queue *q = (A32Queue *)wait->obj0;
        A32Window *w = (A32Window *)wait->obj1;
        int idx = 0;
        *result = ((NVNT_nvnQueueAcquireTexture)wait->fn)(&q->native, &w->native, &idx);
        *out_idx = idx;
        break;
    }
    default: break;
    }
    if (ordered) {
        pthread_mutex_lock(&ordered->submit_mu);
        ++ordered->completed;
        pthread_cond_broadcast(&ordered->submit_turn);
        pthread_mutex_unlock(&ordered->submit_mu);
    }
}

int a32_complete_wait(A32Bindings *b, const A32WaitOp *wait, uint32_t *r,
                      uint32_t result, int32_t out_idx) {
    free(wait->flush_handles);
    switch (wait->kind) {
    case A32_WAIT_QUEUE_FLUSH:
    case A32_WAIT_QUEUE_FINISH:
        --((A32Queue *)wait->obj0)->busy;
        return 1;
    case A32_WAIT_QUEUE_SUBMIT:
        free(wait->heap_handles);
        --((A32Queue *)wait->obj0)->busy;
        return 1;
    case A32_WAIT_QUEUE_FENCE_SYNC:
        --((A32Queue *)wait->obj0)->busy;
        --((A32Sync *)wait->obj1)->busy;
        return 1;
    case A32_WAIT_QUEUE_WAIT_SYNC:
        --((A32Queue *)wait->obj0)->busy;
        --((A32Sync *)wait->obj1)->busy;
        r[0] = result;
        return 1;
    case A32_WAIT_QUEUE_PRESENT:
        --((A32Queue *)wait->obj0)->busy;
        --((A32Window *)wait->obj1)->busy;
        return 1;
    case A32_WAIT_SYNC:
        r[0] = result;
        return 1;
    case A32_WAIT_WINDOW_ACQUIRE: {
        --((A32Window *)wait->obj0)->busy;
        if (wait->obj1) --((A32Sync *)wait->obj1)->busy;
        int32_t *out = object(b, wait->out_addr, sizeof *out, 4, 1);
        if (!out) return -1;
        *out = out_idx;
        r[0] = result;
        return 1;
    }
    case A32_WAIT_QUEUE_ACQUIRE: {
        --((A32Queue *)wait->obj0)->busy;
        --((A32Window *)wait->obj1)->busy;
        int32_t *out = object(b, wait->out_addr, sizeof *out, 4, 1);
        if (!out) return -1;
        *out = out_idx;
        r[0] = result;
        return 1;
    }
    default: return -2;
    }
}

typedef struct {
    uint32_t device, pool;
    int32_t off;
    uint32_t size;
} GuestBufferBuilder;
_Static_assert(sizeof(GuestBufferBuilder) <= sizeof(NVNbufferBuilder), "buffer builder size");

static int buffer_builder(A32Bindings *b, unsigned id, uint32_t *r) {
    int write = id == SLOT_nvnBufferBuilderSetDefaults || id == SLOT_nvnBufferBuilderSetDevice ||
                id == SLOT_nvnBufferBuilderSetStorage;
    void *dst = object(b, r[0], sizeof(GuestBufferBuilder), 4, write);
    if (!dst) return -1;
    GuestBufferBuilder g;
    memcpy(&g, dst, sizeof g);
    switch (id) {
    case SLOT_nvnBufferBuilderSetDefaults:
        g.pool = 0;
        g.off = 0;
        g.size = 0;
        break;
    case SLOT_nvnBufferBuilderSetDevice:
        if (r[1] && !find_device(b, r[1])) return -1;
        g.device = r[1];
        break;
    case SLOT_nvnBufferBuilderSetStorage:
        if ((int32_t)r[2] < 0) return -1;
        g.pool = r[1];
        g.off = (int32_t)r[2];
        g.size = r[3];
        break;
    case SLOT_nvnBufferBuilderGetDevice: r[0] = g.device; return 1;
    case SLOT_nvnBufferBuilderGetMemoryPool: r[0] = g.pool; return 1;
    case SLOT_nvnBufferBuilderGetMemoryOffset: r[0] = (uint32_t)g.off; return 1;
    case SLOT_nvnBufferBuilderGetSize: r[0] = g.size; return 1;
    default: return -2;
    }
    memcpy(dst, &g, sizeof g);
    return 1;
}

// A buffer object initialized over part of another buffer's object: two live NVNbuffers cannot
// share memory, so the game dropped the older one without nvnBufferFinalize and reused its memory
// (Pikmin 3 Deluxe, loading Alph's crash site: a new buffer 4 bytes before an abandoned one).
// Detach the older buffer's address as detach_stack_overlaps does; its native buffer and token
// stay alive for work already recorded. A buffer at exactly the same address is re-initialized
// by init_buffer itself.
// A texture or buffer record under a new object whose guest stamp is gone: the game dropped that
// object without finalizing it and reused its memory (Pikmin 3 Deluxe, loading day 3: a buffer over
// a 192-byte texture). Its address is detached, as for a stack slot; the record lives on by token
// until its pool goes. A record whose stamp is intact still refuses the new object.
static void detach_reused_objects(A32Bindings *b, uint32_t addr, uint32_t size) {
    static unsigned logs;
    uint32_t tsz = texture_guest_bytes(b), base = addr >> 8;
    if (size > 256 || !b->tex_addr_buckets || !b->buf_addr_buckets) return;
    for (int d = -1; d <= 1; ++d) {
        for (A32Texture *t = b->tex_addr_buckets[block_bucket(base + (uint32_t)d)]; t; ) {
            A32Texture *next = t->addr_next;
            if (!t->windows && overlaps(t->addr, tsz, addr, size) && read_stamp(b, t->addr, A32_MAGIC_TEX) != t->token) {
                if (logs++ < 8) fprintf(stderr, "[a32] object 0x%x over texture 0x%x whose memory was reused: its address detached\n", addr, t->addr);
                tex_detach_addr(b, t);
            }
            t = next;
        }
        for (A32Buffer *x = b->buf_addr_buckets[block_bucket(base + (uint32_t)d)]; x; ) {
            A32Buffer *next = x->addr_next;
            if (overlaps(x->addr, sizeof x->native, addr, size) && read_stamp(b, x->addr, A32_MAGIC_BUF) != x->token) {
                if (logs++ < 8) fprintf(stderr, "[a32] object 0x%x over buffer 0x%x whose memory was reused: its address detached\n", addr, x->addr);
                buf_detach_addr(b, x);
            }
            x = next;
        }
    }
}

static void detach_abandoned_buffer(A32Bindings *b, A32Buffer *buf, uint32_t addr, uint32_t size) {
    static unsigned logs;
    if (!buf->addr || buf->addr == addr || !overlaps(buf->addr, sizeof buf->native, addr, size)) return;
    if (logs++ < 4)
        fprintf(stderr, "[a32] nvnBufferInitialize 0x%x over abandoned buffer 0x%x: its address detached\n", addr, buf->addr);
    buf_detach_addr(b, buf);
}
// By the address buckets next to the object, as object_overlaps_non_cmd looks: a walk of every
// record on each init cost Pikmin 3 Deluxe's game thread 23 % at 65,536 records (12 fps on day 2).
static void detach_abandoned_buffers(A32Bindings *b, uint32_t addr, uint32_t size) {
    if (b->buf_addr_buckets && size <= 256) {
        uint32_t base = addr >> 8;
        for (int d = -1; d <= 1; ++d)
            for (A32Buffer *buf = b->buf_addr_buckets[block_bucket(base + (uint32_t)d)]; buf; ) {
                A32Buffer *next = buf->addr_next;
                detach_abandoned_buffer(b, buf, addr, size);
                buf = next;
            }
    } else {
        for (A32Buffer *buf = b->buffers; buf; buf = buf->next) detach_abandoned_buffer(b, buf, addr, size);
    }
}

// Buffer records the game is done with. NVN buffers own no driver resources and Pikmin 3 Deluxe
// drops many without nvnBufferFinalize, so the host's records reached 65,536 while loading day 2
// and the next buffer was refused. At A32_BUF_SWEEP records, and again each time the count has
// doubled since the last sweep, release every record whose guest object no longer carries its
// stamp (the game reused the memory) and every record already detached from its address. Live
// buffers keep their stamps. A32_BUF_LIMIT caps the records that are still live.
enum { A32_BUF_SWEEP = 65536, A32_BUF_LIMIT = 1u << 20 };
static void reclaim_dead_buffers(A32Bindings *b) {
    unsigned before = b->buffer_count, kept = 0, freed = 0;
    for (A32Buffer *buf = b->buffers; buf; ) {
        A32Buffer *next = buf->next;
        if (buf->addr && read_stamp(b, buf->addr, A32_MAGIC_BUF) == buf->token) ++kept;
        else {
            release_buffer_ptr(b, buf);
            ++freed;
        }
        buf = next;
    }
    unsigned next_at = b->buffer_count >= A32_BUF_LIMIT / 2 ? A32_BUF_LIMIT : b->buffer_count * 2;
    b->buffer_sweep_at = next_at < A32_BUF_SWEEP ? A32_BUF_SWEEP : next_at;
    static unsigned logs;
    if (logs++ < 16)
        fprintf(stderr, "[a32] buffer records: %u, %u still live, %u released as dead (memory reused or detached); next sweep at %u\n",
                before, kept, freed, b->buffer_sweep_at);
}

static int init_buffer(A32Bindings *b, void *fn, uint32_t *r) {
    GuestBufferBuilder g;
    const void *src = object(b, r[1], sizeof g, 4, 0);
    if (!src || !object(b, r[0], sizeof(NVNbuffer), 4, 1)) {
        fprintf(stderr, "[a32] nvnBufferInitialize refused: object 0x%x or builder 0x%x not mapped\n", r[0], r[1]);
        return -1;
    }
    memcpy(&g, src, sizeof g);
    A32Pool *pool = find_pool(b, g.pool);
    if (!pool || g.off < 0 || (uint32_t)g.off > pool->bytes ||
        g.size > pool->bytes - (uint32_t)g.off) {
        fprintf(stderr, "[a32] nvnBufferInitialize refused: pool 0x%x %s, off %d size %u, pool bytes %u\n",
                g.pool, pool ? "known" : "unknown", (int)g.off, g.size, pool ? pool->bytes : 0);
        return -1;
    }
    A32Device *dev = g.device ? find_device(b, g.device) : pool->device;
    if (g.device && !dev) {
        fprintf(stderr, "[a32] nvnBufferInitialize refused: device 0x%x unknown\n", g.device);
        return -1;
    }
    detach_stack_overlaps(b, r[0], sizeof(NVNbuffer));
    detach_abandoned_buffers(b, r[0], sizeof(NVNbuffer));
    detach_reused_objects(b, r[0], sizeof(NVNbuffer));
    A32Buffer *existing = find_buffer_by_addr(b, r[0]);
    if (object_overlaps_except(b, r[0], sizeof(NVNbuffer), existing)) {
        fprintf(stderr, "[a32] nvnBufferInitialize refused: object 0x%x (%u bytes) overlaps a live host object (same-address buffer %s)\n",
                r[0], (unsigned)sizeof(NVNbuffer), existing ? "found" : "none");
        describe_overlap(b, r[0], sizeof(NVNbuffer));
        return -1;
    }
    if (!existing && b->buffer_count >= (b->buffer_sweep_at ? b->buffer_sweep_at : A32_BUF_SWEEP))
        reclaim_dead_buffers(b);
    if (!existing && b->buffer_count >= A32_BUF_LIMIT) {
        static unsigned limit_logs;
        if (limit_logs++ < 4)
            fprintf(stderr, "[a32] nvnBufferInitialize 0x%x refused: the host holds %u buffers (limit)\n", r[0], b->buffer_count);
        r[0] = 0;
        return 1;
    }
#define B_PROC(name) ((NVNT_##name)pool_proc(b, SLOT_##name))
    NVNT_nvnBufferBuilderSetDefaults defaults = B_PROC(nvnBufferBuilderSetDefaults);
    NVNT_nvnBufferBuilderSetDevice set_dev = B_PROC(nvnBufferBuilderSetDevice);
    NVNT_nvnBufferBuilderSetStorage set_storage = B_PROC(nvnBufferBuilderSetStorage);
    NVNT_nvnBufferFinalize finish = B_PROC(nvnBufferFinalize);
#undef B_PROC
    if (!defaults || !set_dev || !set_storage || !finish) return -2;
    _Alignas(16) NVNbufferBuilder native_b = {0};
    defaults(&native_b);
    set_dev(&native_b, dev ? &dev->native : NULL);
    set_storage(&native_b, &pool->native, (ptrdiff_t)g.off, (size_t)g.size);
    A32Buffer *buf = calloc(1, sizeof *buf);
    if (!buf) { r[0] = 0; return 1; }
    buf->device = dev;
    buf->pool = pool;
    buf->addr = r[0];
    buf->off = (uint32_t)g.off;
    buf->size = g.size;
    buf->finish = finish;
    r[0] = ((NVNT_nvnBufferInitialize)fn)(&buf->native, &native_b);
    if (b->buffer_logs++ < 4 || !r[0])
        fprintf(stderr, "[a32] nvnBufferInitialize off %u size %u returned %u\n",
                buf->off, buf->size, r[0]);
    if (!r[0]) { note_buf_event(buf->addr, BUF_EV_INIT_FAIL, 0); free(buf); return 1; }
    if (existing) release_buffer_ptr(b, existing);
    buf->token = ++b->obj_serial;
    stamp_guest(b, buf->addr, A32_MAGIC_BUF, buf->token);
    note_buf_event(buf->addr, BUF_EV_INIT, buf->token);
    if (!buf_insert(b, buf)) { finish(&buf->native); free(buf); r[0] = 0; return 1; }
    ++pool->children;
    if (dev) ++dev->children;
    ++b->buffer_count;
    return 1;
}

static int buffer_call(A32Bindings *b, unsigned id, void *fn, uint32_t *r) {
    if (id == SLOT_nvnBufferFinalize) {
        uint64_t tok = 0;
        int stamped = read_stamp_full(b, r[0], A32_MAGIC_BUF, &tok);
        A32Buffer *buf = NULL;
        if (stamped) {
            if (!tok) { stamp_guest(b, r[0], 0, 0); return 1; }
            buf = find_buffer_by_token(b, tok);
        } else {
            buf = find_buffer_by_addr(b, r[0]);
        }
        if (!buf) {
            if (stamped && b->cascaded_buf && tok <= b->obj_serial) {
                stamp_guest(b, r[0], 0, 0);
                return 1;
            }
            return -1;
        }
        stamp_guest(b, r[0], 0, 0);
        if (buf->addr && buf->addr != r[0] &&
            read_stamp(b, buf->addr, A32_MAGIC_BUF) == buf->token)
            stamp_guest(b, buf->addr, 0, 0);
        release_buffer_ptr(b, buf);
        return 1;
    }
    A32Buffer *buf = find_buffer(b, r[0]);
    if (!buf && id == SLOT_nvnBufferSetDebugLabel) {
        // A buffer released with its memory pool (nvnMemoryPoolFinalize's cascade stamps it with
        // token 0) can still have its label cleared before its own Finalize, as Finalize accepts
        // it (Pikmin 3 Deluxe, loading day 2). The label is not kept, so this is a no-op.
        uint64_t tok = 0;
        if (read_stamp_full(b, r[0], A32_MAGIC_BUF, &tok) &&
            (!tok || (b->cascaded_buf && tok <= b->obj_serial)))
            return 1;
    }
    if (!buf) {
        // Diagnostic (6W.4): what the host knows about an unknown buffer.
        uint64_t tok = 0;
        const uint32_t *w = object(b, r[0], 16, 4, 0);
        int stamped = read_stamp_full(b, r[0], A32_MAGIC_BUF, &tok);
        const A32Buffer *below = NULL, *above = NULL;
        unsigned n = 0, detached = 0;
        for (const A32Buffer *x = b->buffers; x; x = x->next) {
            ++n;
            if (!x->addr) { ++detached; continue; }
            if (x->addr <= r[0] && (!below || x->addr > below->addr)) below = x;
            if (x->addr > r[0] && (!above || x->addr < above->addr)) above = x;
        }
        fprintf(stderr, "[a32] unknown buffer 0x%x (%s): words %08x %08x %08x %08x, stamp %s token %llu (serial %llu, %s); "
                "%u buffer records (%u detached), count %u, cascaded %u; nearest below 0x%x token %llu, above 0x%x token %llu\n",
                r[0], names[id], w ? w[0] : 0, w ? w[1] : 0, w ? w[2] : 0, w ? w[3] : 0, stamped ? "present" : "absent",
                (unsigned long long)tok, (unsigned long long)b->obj_serial,
                tok && find_buffer_by_token(b, tok) ? "token known" : "token unknown",
                n, detached, b->buffer_count, b->cascaded_buf,
                below ? below->addr : 0, below ? (unsigned long long)below->token : 0ULL,
                above ? above->addr : 0, above ? (unsigned long long)above->token : 0ULL);
        show_buf_events(r[0]);
        return -1;
    }
    switch (id) {
    case SLOT_nvnBufferSetDebugLabel: ((NVNT_nvnBufferSetDebugLabel)fn)(&buf->native, NULL); break;
    case SLOT_nvnBufferGetMemoryPool: r[0] = buf->pool->addr; break;
    case SLOT_nvnBufferGetMemoryOffset: r[0] = buf->off; break;
    case SLOT_nvnBufferGetSize: r[0] = buf->size; break;
    case SLOT_nvnBufferMap: case SLOT_nvnBufferGetAddress: {
        int gpu = id == SLOT_nvnBufferGetAddress;
        if (buf->pool->is_virtual) {
            if (!gpu) { r[0] = 0; break; }
            uint64_t addr = ((NVNT_nvnBufferGetAddress)fn)(&buf->native);
            uint64_t g = addr ? buf->pool->vgpu_base + buf->off : 0;
            r[0] = (uint32_t)g;
            r[1] = (uint32_t)(g >> 32);
            break;
        }
        uint64_t addr = gpu ? ((NVNT_nvnBufferGetAddress)fn)(&buf->native)
                            : (uintptr_t)((NVNT_nvnBufferMap)fn)(&buf->native);
        if (addr) {
            // init_buffer keeps off + size inside the pool. Check only this buffer's
            // span: a whole pool misses the page fast path and serializes every
            // Map/GetAddress on the instance lock with a page-by-page walk.
            uint32_t span = buf->size ? buf->size : 1;
            uint32_t at = buf->size ? buf->pool->storage + buf->off : buf->pool->storage;
            uint8_t *p = object(b, at, span, 1, 1);
            if (!p || addr != (uintptr_t)(buf->size ? p : p + buf->off)) return -1;
        }
        r[0] = addr ? buf->pool->storage + buf->off : 0;
        if (gpu) r[1] = 0;
        break;
    }
    case SLOT_nvnBufferFlushMappedRange:
    case SLOT_nvnBufferInvalidateMappedRange:
        if ((int32_t)r[1] < 0 || r[1] > buf->size || r[2] > buf->size - r[1]) return -1;
        if (id == SLOT_nvnBufferFlushMappedRange)
            ((NVNT_nvnBufferFlushMappedRange)fn)(&buf->native, (ptrdiff_t)(int32_t)r[1], (size_t)r[2]);
        else ((NVNT_nvnBufferInvalidateMappedRange)fn)(&buf->native, (ptrdiff_t)(int32_t)r[1], (size_t)r[2]);
        break;
    case SLOT_nvnBufferGetDebugID: {
        uint64_t dbg = ((NVNT_nvnBufferGetDebugID)fn)(&buf->native);
        r[0] = (uint32_t)dbg;
        r[1] = (uint32_t)(dbg >> 32);
        break;
    }
    default: return -2;
    }
    return 1;
}

typedef struct {
    uint32_t pool, pad;
    int64_t off;
} GuestEventBuilder;
_Static_assert(sizeof(GuestEventBuilder) <= sizeof(NVNeventBuilder), "event builder size");

static int event_builder(A32Bindings *b, unsigned id, uint32_t *r) {
    int write = id == SLOT_nvnEventBuilderSetDefaults || id == SLOT_nvnEventBuilderSetStorage;
    void *dst = object(b, r[0], sizeof(GuestEventBuilder), 4, write);
    if (!dst) return -1;
    GuestEventBuilder g;
    memcpy(&g, dst, sizeof g);
    switch (id) {
    case SLOT_nvnEventBuilderSetDefaults:
        memset(&g, 0, sizeof g);
        break;
    case SLOT_nvnEventBuilderSetStorage: {
        // AAPCS32 passes int64_t offset in even register pair r2:r3.
        int64_t off = (int64_t)(((uint64_t)r[3] << 32) | r[2]);
        if (off < 0 || off > UINT32_MAX) return -1;
        g.pool = r[1];
        g.pad = 0;
        g.off = off;
        break;
    }
    case SLOT_nvnEventBuilderGetStorage: {
        uint32_t *out_pool = object(b, r[1], 4, 4, 1);
        void *out_off = object(b, r[2], 8, 4, 1);
        if (!out_pool || !out_off) return -1;
        *out_pool = g.pool;
        memcpy(out_off, &g.off, sizeof g.off);
        return 1;
    }
    case SLOT_nvnEventBuilderGetMemoryPool: r[0] = g.pool; return 1;
    case SLOT_nvnEventBuilderGetMemoryOffset:
        r[0] = (uint32_t)(uint64_t)g.off;
        r[1] = (uint32_t)((uint64_t)g.off >> 32);
        return 1;
    default: return -2;
    }
    memcpy(dst, &g, sizeof g);
    return 1;
}

static int init_event(A32Bindings *b, void *fn, uint32_t *r) {
    GuestEventBuilder g;
    const void *src = object(b, r[1], sizeof g, 4, 0);
    if (!src || !object(b, r[0], sizeof(NVNevent), 4, 1)) return -1;
    memcpy(&g, src, sizeof g);
    A32Pool *pool = find_pool(b, g.pool);
    if (!pool || g.off < 0 || (g.off & 3) || pool->bytes < 4 ||
        (uint64_t)g.off > pool->bytes - 4) return -1;
    A32Event **existing = &b->events;
    while (*existing && (*existing)->addr != r[0]) existing = &(*existing)->next;
    if (object_overlaps_except(b, r[0], sizeof(NVNevent), *existing)) return -1;
    if (!*existing && b->event_count >= 4096) { r[0] = 0; return 1; }
    NVNT_nvnEventBuilderSetDefaults defaults = (NVNT_nvnEventBuilderSetDefaults)pool_proc(b, SLOT_nvnEventBuilderSetDefaults);
    NVNT_nvnEventBuilderSetStorage set_storage = (NVNT_nvnEventBuilderSetStorage)pool_proc(b, SLOT_nvnEventBuilderSetStorage);
    NVNT_nvnEventFinalize finish = (NVNT_nvnEventFinalize)pool_proc(b, SLOT_nvnEventFinalize);
    if (!defaults || !set_storage || !finish) return -2;
    _Alignas(16) NVNeventBuilder native_b = {0};
    defaults(&native_b);
    set_storage(&native_b, &pool->native, g.off);
    A32Event *ev = calloc(1, sizeof *ev);
    if (!ev) { r[0] = 0; return 1; }
    ev->pool = pool;
    ev->addr = r[0];
    ev->off = g.off;
    ev->finish = finish;
    r[0] = ((NVNT_nvnEventInitialize)fn)(&ev->native, &native_b);
    if (!r[0]) { free(ev); return 1; }
    if (*existing) release_event(b, existing);
    ev->token = ++b->obj_serial;
    stamp_guest(b, ev->addr, A32_MAGIC_EV, ev->token);
    ev->next = b->events;
    b->events = ev;
    ++pool->children;
    ++b->event_count;
    return 1;
}

static int event_call(A32Bindings *b, unsigned id, void *fn, uint32_t *r) {
    if (id == SLOT_nvnEventFinalize) {
        uint64_t tok = 0;
        int stamped = read_stamp_full(b, r[0], A32_MAGIC_EV, &tok);
        A32Event **link = &b->events;
        while (*link && (*link)->addr != r[0] && (!tok || (*link)->token != tok)) link = &(*link)->next;
        if (!*link) {
            if (stamped && (!tok || (b->cascaded_ev && tok <= b->obj_serial))) {
                stamp_guest(b, r[0], 0, 0);
                return 1;
            }
            return -1;
        }
        stamp_guest(b, r[0], 0, 0);
        if ((*link)->addr && (*link)->addr != r[0]) stamp_guest(b, (*link)->addr, 0, 0);
        release_event(b, link);
        return 1;
    }
    A32Event **link = &b->events;
    while (*link && (*link)->addr != r[0]) link = &(*link)->next;
    A32Event *ev = *link;
    if (!ev) return -1;
    switch (id) {
    case SLOT_nvnEventGetValue: r[0] = ((NVNT_nvnEventGetValue)fn)(&ev->native); break;
    case SLOT_nvnEventSignal: ((NVNT_nvnEventSignal)fn)(&ev->native, (NVNeventSignalMode)r[1], r[2]); break;
    case SLOT_nvnEventGetMemoryPool: r[0] = ev->pool->addr; break;
    case SLOT_nvnEventGetMemoryOffset:
        r[0] = (uint32_t)(uint64_t)ev->off;
        r[1] = (uint32_t)((uint64_t)ev->off >> 32);
        break;
    default: return -2;
    }
    return 1;
}

static void cmd_mem_trampoline(NVNcommandBuffer *native, NVNcommandBufferMemoryEvent event,
                               size_t min_size, void *data) {
    (void)native;
    A32CmdBuf *cmd = (A32CmdBuf *)data;
    if (!cmd || !cmd->cb_guest || !cmd->bindings || !cmd->bindings->callback) return;
    uint32_t need = min_size > UINT32_MAX ? UINT32_MAX : (uint32_t)min_size;
    __atomic_fetch_add(&cmd->pins, 1u, __ATOMIC_ACQ_REL);
    cmd->bindings->callback(cmd->cb_guest, cmd->addr, (uint32_t)event, need, cmd->cb_data_guest);
    __atomic_fetch_sub(&cmd->pins, 1u, __ATOMIC_ACQ_REL);
}

static A32CmdBuf *find_cmd_by_addr(A32Bindings *b, uint32_t addr) {
    if (!addr) return NULL;
    A32CmdBuf **buckets = __atomic_load_n(&b->cmd_buckets, __ATOMIC_ACQUIRE);
    if (buckets) {
        for (A32CmdBuf *c = __atomic_load_n(&buckets[addr_bucket(addr)], __ATOMIC_ACQUIRE); c;
             c = __atomic_load_n(&c->hash_next, __ATOMIC_ACQUIRE))
            if (c->addr == addr) return c;
        return NULL;
    }
    for (A32CmdBuf *c = b->cmds; c; c = c->next)
        if (c->addr == addr) return c;
    return NULL;
}

static int init_cmd(A32Bindings *b, void *fn, uint32_t *r, A32WaitOp *wait) {
    A32Device *dev = find_device(b, r[1]);
    if (!dev || !object(b, r[0], sizeof(NVNcommandBuffer), 4, 1)) return -1;
    int shared = wait && wait->read_only;
    if (shared) {
        if (object_overlaps_non_cmd(b, r[0], sizeof(NVNcommandBuffer), NULL)) return A32_CALL_RETRY_WRLOCK;
        pthread_mutex_lock(&g_cmd_mu);
        A32CmdBuf **buckets = __atomic_load_n(&b->cmd_buckets, __ATOMIC_RELAXED);
        if (!buckets || !b->cmd_finish_fn || b->cmd_count >= 4096 ||
            __atomic_load_n(&b->retired_cmd_count, __ATOMIC_RELAXED) >= 2048) {
            pthread_mutex_unlock(&g_cmd_mu);
            return A32_CALL_RETRY_WRLOCK;
        }
        uint32_t base = r[0] >> 8;
        for (int d = -1; d <= 1; ++d) {
            for (const A32CmdBuf *old = buckets[block_bucket(base + (uint32_t)d)];
                 old; old = old->hash_next) {
                if (overlaps(old->addr, sizeof old->native, r[0], sizeof(NVNcommandBuffer))) {
                    pthread_mutex_unlock(&g_cmd_mu);
                    return A32_CALL_RETRY_WRLOCK;
                }
            }
        }
        A32CmdBuf *cmd = calloc(1, sizeof *cmd);
        if (!cmd) {
            pthread_mutex_unlock(&g_cmd_mu);
            r[0] = 0;
            return 1;
        }
        cmd->bindings = b;
        cmd->device = dev;
        cmd->addr = r[0];
        cmd->finish = (NVNT_nvnCommandBufferFinalize)b->cmd_finish_fn;
        r[0] = ((NVNT_nvnCommandBufferInitialize)fn)(&cmd->native, &dev->native);
        if (__atomic_fetch_add(&b->cmd_logs, 1u, __ATOMIC_RELAXED) < 4 || !r[0])
            fprintf(stderr, "[a32] nvnCommandBufferInitialize returned %u\n", r[0]);
        if (!r[0]) {
            free(cmd);
            pthread_mutex_unlock(&g_cmd_mu);
            return 1;
        }
        (void)cmd_insert(b, cmd);
        __atomic_fetch_add(&dev->children, 1u, __ATOMIC_RELAXED);
        __atomic_fetch_add(&b->cmd_count, 1u, __ATOMIC_RELAXED);
        if (b->diag_presents < A32_DIAG_LIMIT)
            __atomic_fetch_add(&b->diag.cmd_init_ro, 1u, __ATOMIC_RELAXED);
        pthread_mutex_unlock(&g_cmd_mu);
        return 1;
    }
    a32_drain_retired_cmds(b);
    // A worker can reuse a stack temporary after copying an NVN texture to the heap.
    // Only the exclusive path may detach the address from the still-live token.
    detach_stack_overlaps(b, r[0], sizeof(NVNcommandBuffer));
    // Allow per-frame arenas (e.g. sead::FrameHeap) to overwrite unfinalized idle
    // NVNcommandBuffer structs at exact or shifted offsets; still reject overlaps
    // with other object types or an actively recording command buffer.
    if (object_overlaps_inner(b, r[0], sizeof(NVNcommandBuffer), NULL, 1)) return -1;
    if (b->cmd_count >= 4096) {
        A32CmdBuf *idle = NULL;
        for (A32CmdBuf *c = b->cmds_tail; c; c = c->prev) {
            if (!((const cmd_t *)&c->native)->recording &&
                !__atomic_load_n(&c->pins, __ATOMIC_ACQUIRE)) {
                idle = c;
                break;
            }
        }
        if (!idle) {
            fprintf(stderr, "[a32] nvnCommandBufferInitialize: all %u command buffers recording\n", b->cmd_count);
            r[0] = 0;
            return 1;
        }
    }
    NVNT_nvnCommandBufferFinalize finish = (NVNT_nvnCommandBufferFinalize)pool_proc(b, SLOT_nvnCommandBufferFinalize);
    if (!finish) return -2;
    b->cmd_finish_fn = (void *)finish;
    (void)pool_proc(b, SLOT_nvnCommandBufferSetMemoryCallbackData);
    A32CmdBuf *cmd = calloc(1, sizeof *cmd);
    if (!cmd) { r[0] = 0; return 1; }
    cmd->bindings = b;
    cmd->device = dev;
    cmd->addr = r[0];
    cmd->finish = finish;
    r[0] = ((NVNT_nvnCommandBufferInitialize)fn)(&cmd->native, &dev->native);
    if (__atomic_fetch_add(&b->cmd_logs, 1u, __ATOMIC_RELAXED) < 4 || !r[0])
        fprintf(stderr, "[a32] nvnCommandBufferInitialize returned %u\n", r[0]);
    if (!r[0]) { free(cmd); return 1; }
    if (b->cmd_buckets) {
        uint32_t base = cmd->addr >> 8;
        for (int d = -1; d <= 1; ++d) {
            for (A32CmdBuf *old = b->cmd_buckets[block_bucket(base + (uint32_t)d)]; old; ) {
                A32CmdBuf *next = old->hash_next;
                if (overlaps(old->addr, sizeof old->native, cmd->addr, sizeof cmd->native))
                    release_cmd_ptr(b, old, 0);
                old = next;
            }
        }
    } else {
        for (A32CmdBuf *old = b->cmds; old; ) {
            A32CmdBuf *next = old->next;
            if (overlaps(old->addr, sizeof old->native, cmd->addr, sizeof cmd->native))
                release_cmd_ptr(b, old, 0);
            old = next;
        }
    }
    while (b->cmd_count >= 4096) {
        A32CmdBuf *victim = NULL;
        for (A32CmdBuf *c = b->cmds_tail; c; c = c->prev) {
            if (!((const cmd_t *)&c->native)->recording &&
                !__atomic_load_n(&c->pins, __ATOMIC_ACQUIRE)) {
                victim = c;
                break;
            }
        }
        if (!victim) break;
        if (b->cmd_reclaim_logs++ < 2)
            fprintf(stderr, "[a32] reclaimed stale idle A32CmdBuf 0x%x (cmds=%u tex=%u buf=%u prog=%u pools=%u)\n",
                    victim->addr, b->cmd_count, b->texture_count, b->buffer_count, b->program_count, b->pool_count);
        release_cmd_ptr(b, victim, 0);
    }
    if (!cmd_insert(b, cmd)) { finish(&cmd->native); free(cmd); r[0] = 0; return 1; }
    __atomic_fetch_add(&dev->children, 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&b->cmd_count, 1u, __ATOMIC_RELAXED);
    if (b->diag_presents < A32_DIAG_LIMIT)
        __atomic_fetch_add(&b->diag.cmd_init_wr, 1u, __ATOMIC_RELAXED);
    return 1;
}

static int translate_gpu_addr(A32Bindings *b, uint64_t guest_addr, uint64_t size, uint64_t *host_out);

static A32Descriptor *find_descriptor(A32Bindings *b, uint32_t addr, int sampler) {
    if (!addr) return NULL;
    for (A32Descriptor *d = b->descriptors; d; d = d->next)
        if (d->addr == addr && d->sampler == sampler) return d;
    return NULL;
}

static int translate_buffer_ranges(A32Bindings *b, uint32_t addr, int32_t n,
                                   NVNbufferRange *out, int32_t cap) {
    if (n < 0 || n > cap) return 0;
    if (!n) return 1;
    const uint8_t *src = object(b, addr, (uint32_t)n * 16u, 4, 0);
    if (!src) return 0;
    for (int32_t i = 0; i < n; ++i) {
        const uint8_t *e = src + (uint32_t)i * 16u;
        uint64_t gaddr = (uint64_t)rd(e) | ((uint64_t)rd(e + 4) << 32);
        uint64_t gsize = (uint64_t)rd(e + 8) | ((uint64_t)rd(e + 12) << 32);
        uint64_t haddr = 0;
        if (!translate_gpu_addr(b, gaddr, gsize, &haddr)) return 0;
        out[i] = (NVNbufferRange){haddr, gsize};
    }
    return 1;
}

static int read_vfp_f32(const uint8_t *vfp, unsigned idx, float *out) {
    if (!vfp) return 0;
    memcpy(out, vfp + idx * 4u, sizeof *out);
    return 1;
}

static int cmd_skips_lru(unsigned id);

static int cmd_call(A32Bindings *b, unsigned id, void *fn, uint32_t *r, const uint8_t *vfp, A32WaitOp *wait) {
    if (id == SLOT_nvnCommandBufferFinalize) {
        if (wait && wait->read_only) {
            pthread_mutex_lock(&g_cmd_mu);
            A32CmdBuf *cmd = find_cmd_by_addr(b, r[0]);
            if (!cmd) {
                pthread_mutex_unlock(&g_cmd_mu);
                fprintf(stderr, "[a32] %s: unknown cmd 0x%x (cmd_count=%u)\n",
                        names[id], r[0], __atomic_load_n(&b->cmd_count, __ATOMIC_RELAXED));
                return -1;
            }
            release_cmd_ptr(b, cmd, 1);
            if (b->diag_presents < A32_DIAG_LIMIT)
                __atomic_fetch_add(&b->diag.cmd_fini_ro, 1u, __ATOMIC_RELAXED);
            pthread_mutex_unlock(&g_cmd_mu);
        } else {
            A32CmdBuf *cmd = find_cmd_by_addr(b, r[0]);
            if (!cmd) {
                fprintf(stderr, "[a32] %s: unknown cmd 0x%x (cmd_count=%u)\n",
                        names[id], r[0], __atomic_load_n(&b->cmd_count, __ATOMIC_RELAXED));
                return -1;
            }
            release_cmd_ptr(b, cmd, 0);
            if (b->diag_presents < A32_DIAG_LIMIT)
                __atomic_fetch_add(&b->diag.cmd_fini_wr, 1u, __ATOMIC_RELAXED);
        }
        return 1;
    }
    A32CmdBuf *cmd = find_cmd_by_addr(b, r[0]);
    if (!cmd) {
        fprintf(stderr, "[a32] %s: unknown cmd 0x%x (cmd_count=%u)\n",
                names[id], r[0], __atomic_load_n(&b->cmd_count, __ATOMIC_RELAXED));
        return -1;
    }
    // Keep the original LRU touch policy. New shared calls can only
    // reorder this list under its own lock. Lookup uses the hash chain.
    if (!cmd_skips_lru(id)) {
        pthread_mutex_lock(&g_lru_mu);
        cmd_touch(b, cmd);
        pthread_mutex_unlock(&g_lru_mu);
    }
    switch (id) {
    case SLOT_nvnCommandBufferSetDebugLabel: ((NVNT_nvnCommandBufferSetDebugLabel)fn)(&cmd->native, NULL); break;
    case SLOT_nvnCommandBufferSetMemoryCallback: {
        NVNT_nvnCommandBufferSetMemoryCallbackData set_data =
            (NVNT_nvnCommandBufferSetMemoryCallbackData)b->nvn[SLOT_nvnCommandBufferSetMemoryCallbackData];
        if (!set_data) return -2;
        cmd->cb_guest = r[1];
        set_data(&cmd->native, cmd);
        ((NVNT_nvnCommandBufferSetMemoryCallback)fn)(&cmd->native, r[1] ? cmd_mem_trampoline : NULL);
        break;
    }
    case SLOT_nvnCommandBufferSetMemoryCallbackData:
        cmd->cb_data_guest = r[1];
        ((NVNT_nvnCommandBufferSetMemoryCallbackData)fn)(&cmd->native, cmd);
        break;
    case SLOT_nvnCommandBufferGetMemoryCallback: r[0] = cmd->cb_guest; break;
    case SLOT_nvnCommandBufferGetMemoryCallbackData: r[0] = cmd->cb_data_guest; break;
    case SLOT_nvnCommandBufferAddCommandMemory: {
        pthread_once(&g_scan_once, init_scan_stats);
        if (g_scan_interval)
            dirty_scan_record(&g_scan_stats, g_scan_interval, "arm32_overlap", 0, 0, 0, 0);
        const NVNmemoryPool *native_pool = NULL;
        ptrdiff_t off = 0;
        if (r[1]) {
            A32Pool *p = find_pool(b, r[1]);
            if (!p || p->is_virtual || (int32_t)r[2] < 0 || r[2] > p->bytes || r[3] > p->bytes - r[2]) {
                fprintf(stderr, "[a32] AddCommandMemory bad pool=0x%x found=%d virt=%d bytes=0x%x off=0x%x sz=0x%x\n",
                        r[1], !!p, p ? p->is_virtual : -1, p ? p->bytes : 0u, r[2], r[3]);
                return -1;
            }
            native_pool = &p->native;
            off = (ptrdiff_t)(int32_t)r[2];
        }
        ((NVNT_nvnCommandBufferAddCommandMemory)fn)(&cmd->native, native_pool, off, (size_t)r[3]);
        if (b->diag_presents < A32_DIAG_LIMIT)
            __atomic_fetch_add(&b->diag.cmd_mem_adds, 1u, __ATOMIC_RELAXED);
        break;
    }
    case SLOT_nvnCommandBufferAddControlMemory: {
        void *mem = NULL;
        if (r[1] || r[2]) {
            mem = object(b, r[1], r[2], 1, 1);
            if (!mem) return -1;
        }
        ((NVNT_nvnCommandBufferAddControlMemory)fn)(&cmd->native, mem, (size_t)r[2]);
        cmd->ctl_guest = r[1];
        cmd->ctl_size = r[2];
        cmd->ctl_used = 0;
        cmd->has_ctl_snap = 0;
        if (b->diag_presents < A32_DIAG_LIMIT) {
            __atomic_fetch_add(&b->diag.ctl_mem_adds, 1u, __ATOMIC_RELAXED);
            if (mem && r[2] >= sizeof cmd->guest_ctl_snap) {
                memcpy(cmd->guest_ctl_snap, mem, sizeof cmd->guest_ctl_snap);
                cmd->has_ctl_snap = 1;
            }
        }
        break;
    }
    case SLOT_nvnCommandBufferGetCommandMemorySize:
        r[0] = (uint32_t)((NVNT_nvnCommandBufferGetCommandMemorySize)fn)(&cmd->native); break;
    case SLOT_nvnCommandBufferGetCommandMemoryUsed:
        r[0] = (uint32_t)((NVNT_nvnCommandBufferGetCommandMemoryUsed)fn)(&cmd->native);
        if (b->diag_presents < A32_DIAG_LIMIT) {
            __atomic_fetch_add(&b->diag.cmd_used_q, 1u, __ATOMIC_RELAXED);
            if (!r[0]) __atomic_fetch_add(&b->diag.cmd_used_zero, 1u, __ATOMIC_RELAXED);
        }
        break;
    case SLOT_nvnCommandBufferGetCommandMemoryFree:
        r[0] = (uint32_t)((NVNT_nvnCommandBufferGetCommandMemoryFree)fn)(&cmd->native);
        if (b->diag_presents < A32_DIAG_LIMIT)
            __atomic_fetch_add(&b->diag.cmd_free_q, 1u, __ATOMIC_RELAXED);
        break;
    case SLOT_nvnCommandBufferGetControlMemorySize:
        r[0] = (uint32_t)((NVNT_nvnCommandBufferGetControlMemorySize)fn)(&cmd->native); break;
    case SLOT_nvnCommandBufferGetControlMemoryUsed: {
        uint32_t host_used = (uint32_t)((NVNT_nvnCommandBufferGetControlMemoryUsed)fn)(&cmd->native);
        r[0] = host_used ? host_used : cmd->ctl_used;
        if (b->diag_presents < A32_DIAG_LIMIT) {
            __atomic_fetch_add(&b->diag.ctl_used_q, 1u, __ATOMIC_RELAXED);
            if (!r[0]) __atomic_fetch_add(&b->diag.ctl_used_zero, 1u, __ATOMIC_RELAXED);
        }
        break;
    }
    case SLOT_nvnCommandBufferGetControlMemoryFree: {
        uint32_t host_free = (uint32_t)((NVNT_nvnCommandBufferGetControlMemoryFree)fn)(&cmd->native);
        r[0] = (host_free == cmd->ctl_size && cmd->ctl_used <= host_free)
                   ? (host_free - cmd->ctl_used)
                   : host_free;
        if (b->diag_presents < A32_DIAG_LIMIT)
            __atomic_fetch_add(&b->diag.ctl_free_q, 1u, __ATOMIC_RELAXED);
        break;
    }
    case SLOT_nvnCommandBufferBeginRecording:
        cmd->diag = (A32ListCounts){0};
        cmd->has_cb_snap = 0;
        if (b->diag_presents < A32_DIAG_LIMIT) {
            const void *cb_mem = object(b, cmd->addr, sizeof cmd->guest_cb_snap, 4, 0);
            if (cb_mem) {
                memcpy(cmd->guest_cb_snap, cb_mem, sizeof cmd->guest_cb_snap);
                cmd->has_cb_snap = 1;
            }
        }
        ((NVNT_nvnCommandBufferBeginRecording)fn)(&cmd->native); break;
    case SLOT_nvnCommandBufferEndRecording: {
        NVNcommandHandle native = ((NVNT_nvnCommandBufferEndRecording)fn)(&cmd->native);
        uint64_t tok = encode_cmd_handle(b, native);
        if (native && !tok) return -1;
        if (native && cmd->ctl_size) {
            uint32_t step = cmd->ctl_size >= 32u ? 32u : cmd->ctl_size;
            if (step <= cmd->ctl_size - cmd->ctl_used) cmd->ctl_used += step;
            else cmd->ctl_used = cmd->ctl_size;
        }
        if (b->diag_presents < A32_DIAG_LIMIT) {
            uint64_t direct_draws = cmd->diag.direct;
            uint32_t tag = (uint32_t)(tok >> 32);
            if (tag == 1) __atomic_fetch_add(&b->diag.end_tag1, 1u, __ATOMIC_RELAXED);
            else if (tag == 2) __atomic_fetch_add(&b->diag.end_tag2, 1u, __ATOMIC_RELAXED);
            int cb_mut = -1, ctl_mut = -1;
            if (cmd->has_cb_snap) {
                const uint8_t *cb_mem = object(b, cmd->addr, sizeof cmd->guest_cb_snap, 4, 0);
                if (cb_mem && memcmp(cb_mem, cmd->guest_cb_snap, sizeof cmd->guest_cb_snap) != 0) {
                    __atomic_fetch_add(&b->diag.guest_cb_mutated, 1u, __ATOMIC_RELAXED);
                    for (unsigned i = 0; i < sizeof cmd->guest_cb_snap; ++i)
                        if (cb_mem[i] != cmd->guest_cb_snap[i]) { cb_mut = (int)i; break; }
                }
            }
            if (cmd->has_ctl_snap && cmd->ctl_guest) {
                const uint8_t *ctl_mem = object(b, cmd->ctl_guest, sizeof cmd->guest_ctl_snap, 1, 0);
                if (ctl_mem && memcmp(ctl_mem, cmd->guest_ctl_snap, sizeof cmd->guest_ctl_snap) != 0) {
                    __atomic_fetch_add(&b->diag.guest_ctl_mutated, 1u, __ATOMIC_RELAXED);
                    for (unsigned i = 0; i < sizeof cmd->guest_ctl_snap; ++i)
                        if (ctl_mem[i] != cmd->guest_ctl_snap[i]) { ctl_mut = (int)i; break; }
                }
            }
            pthread_mutex_lock(&g_diag_mu);
            trace_end(b, cmd, native);
            uint32_t lr = r[14];
            int seen = 0;
            for (unsigned i = 0; i < b->end_lr_count; ++i)
                if (b->end_lrs[i] == lr) { seen = 1; break; }
            if (!seen && b->end_lr_count < 8) {
                b->end_lrs[b->end_lr_count++] = lr;
                fprintf(stderr, "[a32] end sample lr=0x%x cmd=0x%x list=%08x tag=%u draws=%llu used=%llu cbMut=%d ctlMut=%d ctlSz=%u\n",
                        lr, cmd->addr, a32_diag_id((uint64_t)(uintptr_t)native), tag,
                        (unsigned long long)direct_draws,
                        (unsigned long long)((const cmd_t *)&cmd->native)->used,
                        cb_mut, ctl_mut, cmd->ctl_size);
            }
            pthread_mutex_unlock(&g_diag_mu);
        }
        r[0] = (uint32_t)tok;
        r[1] = (uint32_t)(tok >> 32);
        break;
    }
    case SLOT_nvnCommandBufferIsRecording:
        r[0] = ((NVNT_nvnCommandBufferIsRecording)fn)(&cmd->native); break;
    case SLOT_nvnCommandBufferCallCommands: case SLOT_nvnCommandBufferCopyCommands: {
        int32_t n = (int32_t)r[1];
        NVNcommandHandle local[16], *list = NULL, *heap = NULL;
        if (!decode_cmd_list(b, r[2], n, local, 16, &list, &heap)) return -1;
        if (b->diag_presents < A32_DIAG_LIMIT) {
            pthread_mutex_lock(&g_diag_mu);
            trace_refs(b, cmd, list, n);
            pthread_mutex_unlock(&g_diag_mu);
        }
        if (id == SLOT_nvnCommandBufferCallCommands)
            ((NVNT_nvnCommandBufferCallCommands)fn)(&cmd->native, n, list);
        else ((NVNT_nvnCommandBufferCopyCommands)fn)(&cmd->native, n, list);
        free(heap);
        break;
    }
    case SLOT_nvnCommandBufferPushDebugGroupStatic: case SLOT_nvnCommandBufferPushDebugGroupDynamic:
    case SLOT_nvnCommandBufferPushDebugGroup: case SLOT_nvnCommandBufferPopDebugGroup:
    case SLOT_nvnCommandBufferPopDebugGroupId: case SLOT_nvnCommandBufferInsertDebugMarkerStatic:
    case SLOT_nvnCommandBufferInsertDebugMarkerDynamic: case SLOT_nvnCommandBufferInsertDebugMarker:
    case SLOT_nvnCommandBufferInsertDebugMarkerCompute: case SLOT_nvnCommandBufferInsertDebugMarkerGraphics:
    case SLOT_nvnCommandBufferPopDebugGroupCompute: case SLOT_nvnCommandBufferPopDebugGroupGraphics:
    case SLOT_nvnCommandBufferPushDebugGroupCompute: case SLOT_nvnCommandBufferPushDebugGroupGraphics:
        break;
    // ---------- Pipeline state, program and descriptor pool binds ----------
    case SLOT_nvnCommandBufferBindBlendState: {
        const void *src = r[1] ? object(b, r[1], sizeof(NVNblendState), 4, 0) : NULL;
        if (r[1] && !src) return -1;
        _Alignas(8) NVNblendState tmp;
        if (src) memcpy(&tmp, src, sizeof tmp);
        ((NVNT_nvnCommandBufferBindBlendState)fn)(&cmd->native, src ? &tmp : NULL);
        break;
    }
    case SLOT_nvnCommandBufferBindChannelMaskState: {
        const NVNchannelMaskState *s = r[1] ? object(b, r[1], sizeof *s, 4, 0) : NULL;
        if (r[1] && !s) return -1;
        ((NVNT_nvnCommandBufferBindChannelMaskState)fn)(&cmd->native, s);
        break;
    }
    case SLOT_nvnCommandBufferBindColorState: {
        const NVNcolorState *s = r[1] ? object(b, r[1], sizeof *s, 4, 0) : NULL;
        if (r[1] && !s) return -1;
        ((NVNT_nvnCommandBufferBindColorState)fn)(&cmd->native, s);
        break;
    }
    case SLOT_nvnCommandBufferBindMultisampleState: {
        const NVNmultisampleState *s = r[1] ? object(b, r[1], sizeof *s, 4, 0) : NULL;
        if (r[1] && !s) return -1;
        ((NVNT_nvnCommandBufferBindMultisampleState)fn)(&cmd->native, s);
        break;
    }
    case SLOT_nvnCommandBufferBindPolygonState: {
        const NVNpolygonState *s = r[1] ? object(b, r[1], sizeof *s, 4, 0) : NULL;
        if (r[1] && !s) return -1;
        ((NVNT_nvnCommandBufferBindPolygonState)fn)(&cmd->native, s);
        break;
    }
    case SLOT_nvnCommandBufferBindDepthStencilState: {
        const void *src = r[1] ? object(b, r[1], sizeof(NVNdepthStencilState), 4, 0) : NULL;
        if (r[1] && !src) return -1;
        _Alignas(8) NVNdepthStencilState tmp;
        if (src) memcpy(&tmp, src, sizeof tmp);
        ((NVNT_nvnCommandBufferBindDepthStencilState)fn)(&cmd->native, src ? &tmp : NULL);
        break;
    }
    case SLOT_nvnCommandBufferBindVertexAttribState: {
        int32_t n = (int32_t)r[1];
        if (n < 0 || n > 16) return -1;
        const NVNvertexAttribState *s = n ? object(b, r[2], (uint32_t)n * sizeof *s, 4, 0) : NULL;
        if (n && !s) return -1;
        ((NVNT_nvnCommandBufferBindVertexAttribState)fn)(&cmd->native, n, s);
        break;
    }
    case SLOT_nvnCommandBufferBindVertexStreamState: {
        int32_t n = (int32_t)r[1];
        if (n < 0 || n > 16) return -1;
        const void *src = n ? object(b, r[2], (uint32_t)n * sizeof(NVNvertexStreamState), 4, 0) : NULL;
        if (n && !src) return -1;
        _Alignas(8) NVNvertexStreamState tmp[16];
        if (n) memcpy(tmp, src, (uint32_t)n * sizeof tmp[0]);
        ((NVNT_nvnCommandBufferBindVertexStreamState)fn)(&cmd->native, n, n ? tmp : NULL);
        break;
    }
    case SLOT_nvnCommandBufferBindProgram: {
        A32Program *p = r[1] ? find_program(b, r[1]) : NULL;
        if (r[1] && !p) return -1;
        ((NVNT_nvnCommandBufferBindProgram)fn)(&cmd->native, p ? &p->native : NULL, (int32_t)r[2]);
        break;
    }
    case SLOT_nvnCommandBufferSetTexturePool: {
        A32Descriptor *d = r[1] ? find_descriptor(b, r[1], 0) : NULL;
        if (r[1] && !d) return -1;
        ((NVNT_nvnCommandBufferSetTexturePool)fn)(&cmd->native, d ? &d->native.texture : NULL);
        break;
    }
    case SLOT_nvnCommandBufferSetSamplerPool: {
        A32Descriptor *d = r[1] ? find_descriptor(b, r[1], 1) : NULL;
        if (r[1] && !d) return -1;
        ((NVNT_nvnCommandBufferSetSamplerPool)fn)(&cmd->native, d ? &d->native.sampler : NULL);
        break;
    }
    case SLOT_nvnCommandBufferSetShaderScratchMemory: {
        A32Pool *p = r[1] ? find_pool(b, r[1]) : NULL;
        if (r[1] && (!p || (int32_t)r[2] < 0 || r[2] > p->bytes || r[3] > p->bytes - r[2])) return -1;
        ((NVNT_nvnCommandBufferSetShaderScratchMemory)fn)(&cmd->native, p ? &p->native : NULL,
                                                          (ptrdiff_t)(int32_t)r[2], (size_t)r[3]);
        break;
    }
    // ---------- Buffer / texture / sampler / image binds ----------
    case SLOT_nvnCommandBufferBindVertexBuffer:
    case SLOT_nvnCommandBufferBindTransformFeedbackBuffer: {
        uint64_t gaddr = (uint64_t)r[2] | ((uint64_t)r[3] << 32), haddr = 0;
        uint32_t sz = 0;
        if (!stack_u32(b, r, 0, &sz) || !translate_gpu_addr(b, gaddr, sz, &haddr)) return -1;
        if (id == SLOT_nvnCommandBufferBindVertexBuffer)
            ((NVNT_nvnCommandBufferBindVertexBuffer)fn)(&cmd->native, (int32_t)r[1], haddr, (size_t)sz);
        else
            ((NVNT_nvnCommandBufferBindTransformFeedbackBuffer)fn)(&cmd->native, (int32_t)r[1], haddr, (size_t)sz);
        break;
    }
    case SLOT_nvnCommandBufferBindVertexBuffers:
    case SLOT_nvnCommandBufferBindTransformFeedbackBuffers: {
        int32_t n = (int32_t)r[2];
        NVNbufferRange rg[16];
        if (!translate_buffer_ranges(b, r[3], n, rg, 16)) return -1;
        if (id == SLOT_nvnCommandBufferBindVertexBuffers)
            ((NVNT_nvnCommandBufferBindVertexBuffers)fn)(&cmd->native, (int32_t)r[1], n, n ? rg : NULL);
        else
            ((NVNT_nvnCommandBufferBindTransformFeedbackBuffers)fn)(&cmd->native, (int32_t)r[1], n, n ? rg : NULL);
        break;
    }
    case SLOT_nvnCommandBufferBindUniformBuffer:
    case SLOT_nvnCommandBufferBindStorageBuffer: {
        uint64_t gaddr = 0, haddr = 0;
        uint32_t sz = 0;
        if (!stack_u64(b, r, 0, &gaddr) || !stack_u32(b, r, 8, &sz) ||
            !translate_gpu_addr(b, gaddr, sz, &haddr)) return -1;
        if (id == SLOT_nvnCommandBufferBindUniformBuffer)
            ((NVNT_nvnCommandBufferBindUniformBuffer)fn)(&cmd->native, (NVNshaderStage)r[1],
                                                         (int32_t)r[2], haddr, (size_t)sz);
        else
            ((NVNT_nvnCommandBufferBindStorageBuffer)fn)(&cmd->native, (NVNshaderStage)r[1],
                                                         (int32_t)r[2], haddr, (size_t)sz);
        break;
    }
    case SLOT_nvnCommandBufferBindUniformBuffers:
    case SLOT_nvnCommandBufferBindStorageBuffers: {
        uint32_t rg_addr = 0;
        int32_t n = (int32_t)r[3];
        NVNbufferRange rg[32];
        if (!stack_u32(b, r, 0, &rg_addr) || !translate_buffer_ranges(b, rg_addr, n, rg, 32)) return -1;
        if (id == SLOT_nvnCommandBufferBindUniformBuffers)
            ((NVNT_nvnCommandBufferBindUniformBuffers)fn)(&cmd->native, (NVNshaderStage)r[1],
                                                          (int32_t)r[2], n, n ? rg : NULL);
        else
            ((NVNT_nvnCommandBufferBindStorageBuffers)fn)(&cmd->native, (NVNshaderStage)r[1],
                                                          (int32_t)r[2], n, n ? rg : NULL);
        break;
    }
    case SLOT_nvnCommandBufferBindTexture:
    case SLOT_nvnCommandBufferBindImage:
    case SLOT_nvnCommandBufferBindSeparateTexture:
    case SLOT_nvnCommandBufferBindSeparateSampler: {
        uint64_t h = 0;
        if (!stack_u64(b, r, 0, &h)) return -1;
        if (id == SLOT_nvnCommandBufferBindTexture)
            ((NVNT_nvnCommandBufferBindTexture)fn)(&cmd->native, (NVNshaderStage)r[1], (int32_t)r[2], h);
        else if (id == SLOT_nvnCommandBufferBindImage)
            ((NVNT_nvnCommandBufferBindImage)fn)(&cmd->native, (NVNshaderStage)r[1], (int32_t)r[2], h);
        else if (id == SLOT_nvnCommandBufferBindSeparateTexture)
            ((NVNT_nvnCommandBufferBindSeparateTexture)fn)(&cmd->native, (NVNshaderStage)r[1],
                                                           (int32_t)r[2], (NVNseparateTextureHandle){h});
        else
            ((NVNT_nvnCommandBufferBindSeparateSampler)fn)(&cmd->native, (NVNshaderStage)r[1],
                                                           (int32_t)r[2], (NVNseparateSamplerHandle){h});
        break;
    }
    case SLOT_nvnCommandBufferBindTextures:
    case SLOT_nvnCommandBufferBindImages:
    case SLOT_nvnCommandBufferBindSeparateTextures:
    case SLOT_nvnCommandBufferBindSeparateSamplers: {
        uint32_t h_addr = 0;
        int32_t n = (int32_t)r[3];
        if (n < 0 || n > 32 || !stack_u32(b, r, 0, &h_addr)) return -1;
        const void *src = n ? object(b, h_addr, (uint32_t)n * 8u, 4, 0) : NULL;
        if (n && !src) return -1;
        _Alignas(8) uint64_t h[32];
        if (n) memcpy(h, src, (uint32_t)n * 8u);
        if (id == SLOT_nvnCommandBufferBindTextures)
            ((NVNT_nvnCommandBufferBindTextures)fn)(&cmd->native, (NVNshaderStage)r[1],
                                                    (int32_t)r[2], n, n ? h : NULL);
        else if (id == SLOT_nvnCommandBufferBindImages)
            ((NVNT_nvnCommandBufferBindImages)fn)(&cmd->native, (NVNshaderStage)r[1],
                                                  (int32_t)r[2], n, n ? h : NULL);
        else if (id == SLOT_nvnCommandBufferBindSeparateTextures)
            ((NVNT_nvnCommandBufferBindSeparateTextures)fn)(&cmd->native, (NVNshaderStage)r[1],
                                                            (int32_t)r[2], n, n ? (const NVNseparateTextureHandle *)h : NULL);
        else
            ((NVNT_nvnCommandBufferBindSeparateSamplers)fn)(&cmd->native, (NVNshaderStage)r[1],
                                                            (int32_t)r[2], n, n ? (const NVNseparateSamplerHandle *)h : NULL);
        break;
    }
    // ---------- Render targets, clears, viewports, scissors and dynamic state ----------
    case SLOT_nvnCommandBufferSetRenderTargets: {
        int32_t n = (int32_t)r[1];
        uint32_t depth_addr = 0, dview_addr = 0;
        if (n < 0 || n > 8 || !stack_u32(b, r, 0, &depth_addr) || !stack_u32(b, r, 4, &dview_addr)) {
            fprintf(stderr, "[a32] SetRenderTargets bad hdr n=%d sp=0x%x\n", n, r[13]);
            return -1;
        }
        const NVNtexture *colors[8] = {0};
        const NVNtextureView *cviews[8] = {0};
        if (n && r[2]) {
            const uint8_t *arr = object(b, r[2], (uint32_t)n * 4u, 4, 0);
            if (!arr) {
                fprintf(stderr, "[a32] SetRenderTargets bad color arr 0x%x n=%d\n", r[2], n);
                return -1;
            }
            for (int32_t i = 0; i < n; ++i) {
                uint32_t ta = rd(arr + 4 * i);
                if (!ta) continue;
                A32Texture *t = find_texture(b, ta, wait);
                if (wait && wait->retry_writer) return A32_CALL_RETRY_WRLOCK;
                if (!t) {
                    uint64_t tok = 0;
                    int st = read_stamp_full(b, ta, A32_MAGIC_TEX, &tok);
                    uint32_t gp = 0;
                    uint64_t gptok = 0;
                    int plive = 0;
                    const void *gs = st ? object(b, ta, sizeof(GuestTexture), 4, 0) : NULL;
                    if (gs) {
                        GuestTexture gt;
                        memcpy(&gt, gs, sizeof gt);
                        gp = gt.pool;
                        gptok = gt.pool_token;
                        A32Pool *pp = gp ? find_pool(b, gp) : NULL;
                        plive = pp && pp->token == gptok;
                    }
                    fprintf(stderr, "[a32] SetRenderTargets missing color[%d] 0x%x stamped=%d tok=%llu pool=0x%x ptok=%llu plive=%d (depth=0x%x)\n",
                            i, ta, st, (unsigned long long)tok, gp, (unsigned long long)gptok, plive, depth_addr);
                    return -1;
                }
                colors[i] = &t->native;
            }
        }
        if (n && r[3]) {
            const uint8_t *arr = object(b, r[3], (uint32_t)n * 4u, 4, 0);
            if (!arr) {
                fprintf(stderr, "[a32] SetRenderTargets bad cview arr 0x%x n=%d\n", r[3], n);
                return -1;
            }
            for (int32_t i = 0; i < n; ++i) {
                uint32_t va = rd(arr + 4 * i);
                if (!va) continue;
                const NVNtextureView *v = object(b, va, sizeof(view_t), 4, 0);
                if (!v) {
                    fprintf(stderr, "[a32] SetRenderTargets bad cview[%d] 0x%x\n", i, va);
                    return -1;
                }
                cviews[i] = v;
            }
        }
        A32Texture *dt = depth_addr ? find_texture(b, depth_addr, wait) : NULL;
        if (wait && wait->retry_writer) return A32_CALL_RETRY_WRLOCK;
        const NVNtextureView *dv = dview_addr ? object(b, dview_addr, sizeof(view_t), 4, 0) : NULL;
        if ((depth_addr && !dt) || (dview_addr && !dv)) {
            uint64_t tok = 0;
            int st = depth_addr ? read_stamp_full(b, depth_addr, A32_MAGIC_TEX, &tok) : 0;
            fprintf(stderr, "[a32] SetRenderTargets bad depth=0x%x (found=%d stamped=%d tok=%llu) dview=0x%x (ok=%d)\n",
                    depth_addr, !!dt, st, (unsigned long long)tok, dview_addr, !!dv);
            return -1;
        }
        ((NVNT_nvnCommandBufferSetRenderTargets)fn)(&cmd->native, n,
            (n && r[2]) ? colors : NULL, (n && r[3]) ? cviews : NULL,
            dt ? &dt->native : NULL, dv);
        break;
    }
    case SLOT_nvnCommandBufferClearColor:
    case SLOT_nvnCommandBufferClearColori:
    case SLOT_nvnCommandBufferClearColorui: {
        const void *col = object(b, r[2], 16, 4, 0);
        if (!col) return -1;
        if (id == SLOT_nvnCommandBufferClearColor)
            ((NVNT_nvnCommandBufferClearColor)fn)(&cmd->native, (int32_t)r[1], (const float *)col, (int32_t)r[3]);
        else if (id == SLOT_nvnCommandBufferClearColori)
            ((NVNT_nvnCommandBufferClearColori)fn)(&cmd->native, (int32_t)r[1], (const int *)col, (int32_t)r[3]);
        else
            ((NVNT_nvnCommandBufferClearColorui)fn)(&cmd->native, (int32_t)r[1], (const uint32_t *)col, (int32_t)r[3]);
        break;
    }
    case SLOT_nvnCommandBufferClearDepthStencil: {
        float depth = 0.0f;
        if (!read_vfp_f32(vfp, 0, &depth)) return -1;
        ((NVNT_nvnCommandBufferClearDepthStencil)fn)(&cmd->native, depth, r[1], (int32_t)r[2], (int32_t)r[3]);
        break;
    }
    case SLOT_nvnCommandBufferClearTexture:
    case SLOT_nvnCommandBufferClearTexturei:
    case SLOT_nvnCommandBufferClearTextureui: {
        uint32_t col_addr = 0, mask = 0;
        if (!stack_u32(b, r, 0, &col_addr) || !stack_u32(b, r, 4, &mask)) return -1;
        A32Texture *t = find_texture(b, r[1], wait);
        if (wait && wait->retry_writer) return A32_CALL_RETRY_WRLOCK;
        const NVNtextureView *v = r[2] ? object(b, r[2], sizeof(view_t), 4, 0) : NULL;
        const NVNcopyRegion *reg = r[3] ? object(b, r[3], sizeof *reg, 4, 0) : NULL;
        const void *col = object(b, col_addr, 16, 4, 0);
        if (!t || (r[2] && !v) || (r[3] && !reg) || !col) return -1;
        if (id == SLOT_nvnCommandBufferClearTexture)
            ((NVNT_nvnCommandBufferClearTexture)fn)(&cmd->native, &t->native, v, reg, (const float *)col, (int32_t)mask);
        else if (id == SLOT_nvnCommandBufferClearTexturei)
            ((NVNT_nvnCommandBufferClearTexturei)fn)(&cmd->native, &t->native, v, reg, (const int *)col, (int32_t)mask);
        else
            ((NVNT_nvnCommandBufferClearTextureui)fn)(&cmd->native, &t->native, v, reg, (const uint32_t *)col, (int32_t)mask);
        break;
    }
    case SLOT_nvnCommandBufferClearBuffer: {
        uint64_t gaddr = (uint64_t)r[2] | ((uint64_t)r[3] << 32), haddr = 0;
        uint32_t sz = 0, val = 0;
        if (!stack_u32(b, r, 0, &sz) || !stack_u32(b, r, 4, &val) ||
            !translate_gpu_addr(b, gaddr, sz, &haddr)) return -1;
        ((NVNT_nvnCommandBufferClearBuffer)fn)(&cmd->native, haddr, (size_t)sz, val);
        break;
    }
    case SLOT_nvnCommandBufferSetViewport:
    case SLOT_nvnCommandBufferSetScissor: {
        uint32_t h = 0;
        if (!stack_u32(b, r, 0, &h)) return -1;
        if (id == SLOT_nvnCommandBufferSetViewport)
            ((NVNT_nvnCommandBufferSetViewport)fn)(&cmd->native, (int32_t)r[1], (int32_t)r[2],
                                                   (int32_t)r[3], (int32_t)h);
        else
            ((NVNT_nvnCommandBufferSetScissor)fn)(&cmd->native, (int32_t)r[1], (int32_t)r[2],
                                                  (int32_t)r[3], (int32_t)h);
        break;
    }
    case SLOT_nvnCommandBufferSetViewports:
    case SLOT_nvnCommandBufferSetScissors:
    case SLOT_nvnCommandBufferSetViewportSwizzles: {
        int32_t n = (int32_t)r[2];
        if (n < 0 || n > 16) return -1;
        const void *arr = n ? object(b, r[3], (uint32_t)n * 16u, 4, 0) : NULL;
        if (n && !arr) return -1;
        if (id == SLOT_nvnCommandBufferSetViewports)
            ((NVNT_nvnCommandBufferSetViewports)fn)(&cmd->native, (int32_t)r[1], n, (const float *)arr);
        else if (id == SLOT_nvnCommandBufferSetScissors)
            ((NVNT_nvnCommandBufferSetScissors)fn)(&cmd->native, (int32_t)r[1], n, (const int *)arr);
        else
            ((NVNT_nvnCommandBufferSetViewportSwizzles)fn)(&cmd->native, (int32_t)r[1], n,
                                                           (const NVNviewportSwizzle *)arr);
        break;
    }
    case SLOT_nvnCommandBufferSetDepthRange: {
        float n = 0.0f, f = 0.0f;
        if (!read_vfp_f32(vfp, 0, &n) || !read_vfp_f32(vfp, 1, &f)) return -1;
        ((NVNT_nvnCommandBufferSetDepthRange)fn)(&cmd->native, n, f);
        break;
    }
    case SLOT_nvnCommandBufferSetDepthBounds: {
        float n = 0.0f, f = 0.0f;
        if (!read_vfp_f32(vfp, 0, &n) || !read_vfp_f32(vfp, 1, &f)) return -1;
        ((NVNT_nvnCommandBufferSetDepthBounds)fn)(&cmd->native, r[1], n, f);
        break;
    }
    case SLOT_nvnCommandBufferSetDepthRanges: {
        int32_t n = (int32_t)r[2];
        if (n < 0 || n > 16) return -1;
        const float *arr = n ? object(b, r[3], (uint32_t)n * 8u, 4, 0) : NULL;
        if (n && !arr) return -1;
        ((NVNT_nvnCommandBufferSetDepthRanges)fn)(&cmd->native, (int32_t)r[1], n, arr);
        break;
    }
    case SLOT_nvnCommandBufferSetStencilValueMask:
        ((NVNT_nvnCommandBufferSetStencilValueMask)fn)(&cmd->native, (NVNface)r[1], (int32_t)r[2]); break;
    case SLOT_nvnCommandBufferSetStencilMask:
        ((NVNT_nvnCommandBufferSetStencilMask)fn)(&cmd->native, (NVNface)r[1], (int32_t)r[2]); break;
    case SLOT_nvnCommandBufferSetStencilRef:
        ((NVNT_nvnCommandBufferSetStencilRef)fn)(&cmd->native, (NVNface)r[1], (int32_t)r[2]); break;
    case SLOT_nvnCommandBufferSetBlendColor: {
        const float *c = object(b, r[1], 16, 4, 0);
        if (!c) return -1;
        ((NVNT_nvnCommandBufferSetBlendColor)fn)(&cmd->native, c);
        break;
    }
    case SLOT_nvnCommandBufferSetPointSize:
    case SLOT_nvnCommandBufferSetLineWidth:
    case SLOT_nvnCommandBufferSetAlphaRef:
    case SLOT_nvnCommandBufferSetConservativeRasterDilate: {
        float v = 0.0f;
        if (!read_vfp_f32(vfp, 0, &v)) return -1;
        if (id == SLOT_nvnCommandBufferSetPointSize)
            ((NVNT_nvnCommandBufferSetPointSize)fn)(&cmd->native, v);
        else if (id == SLOT_nvnCommandBufferSetLineWidth)
            ((NVNT_nvnCommandBufferSetLineWidth)fn)(&cmd->native, v);
        else if (id == SLOT_nvnCommandBufferSetAlphaRef)
            ((NVNT_nvnCommandBufferSetAlphaRef)fn)(&cmd->native, v);
        else
            ((NVNT_nvnCommandBufferSetConservativeRasterDilate)fn)(&cmd->native, v);
        break;
    }
    case SLOT_nvnCommandBufferSetPolygonOffsetClamp: {
        float f = 0.0f, u = 0.0f, c = 0.0f;
        if (!read_vfp_f32(vfp, 0, &f) || !read_vfp_f32(vfp, 1, &u) || !read_vfp_f32(vfp, 2, &c)) return -1;
        ((NVNT_nvnCommandBufferSetPolygonOffsetClamp)fn)(&cmd->native, f, u, c);
        break;
    }
    case SLOT_nvnCommandBufferSetSampleMask:
        ((NVNT_nvnCommandBufferSetSampleMask)fn)(&cmd->native, (int32_t)r[1]); break;
    case SLOT_nvnCommandBufferSetRasterizerDiscard:
        ((NVNT_nvnCommandBufferSetRasterizerDiscard)fn)(&cmd->native, r[1]); break;
    case SLOT_nvnCommandBufferSetDepthClamp:
        ((NVNT_nvnCommandBufferSetDepthClamp)fn)(&cmd->native, r[1]); break;
    case SLOT_nvnCommandBufferSetConservativeRasterEnable:
        ((NVNT_nvnCommandBufferSetConservativeRasterEnable)fn)(&cmd->native, r[1]); break;
    case SLOT_nvnCommandBufferSetPatchSize:
        ((NVNT_nvnCommandBufferSetPatchSize)fn)(&cmd->native, (int32_t)r[1]); break;
    case SLOT_nvnCommandBufferSetTiledCacheAction:
        ((NVNT_nvnCommandBufferSetTiledCacheAction)fn)(&cmd->native, (NVNtiledCacheAction)r[1]); break;
    case SLOT_nvnCommandBufferSetRenderEnable:
        ((NVNT_nvnCommandBufferSetRenderEnable)fn)(&cmd->native, r[1]); break;
    case SLOT_nvnCommandBufferDiscardColor:
        ((NVNT_nvnCommandBufferDiscardColor)fn)(&cmd->native, (int32_t)r[1]); break;
    case SLOT_nvnCommandBufferBarrier:
        ((NVNT_nvnCommandBufferBarrier)fn)(&cmd->native, (int32_t)r[1]); break;
    case SLOT_nvnCommandBufferResetCounter:
        ((NVNT_nvnCommandBufferResetCounter)fn)(&cmd->native, (NVNcounterType)r[1]); break;
    case SLOT_nvnCommandBufferSetPrimitiveRestart:
        ((NVNT_nvnCommandBufferSetPrimitiveRestart)fn)(&cmd->native, r[1], (int32_t)r[2]); break;
    case SLOT_nvnCommandBufferSetTiledCacheTileSize:
        ((NVNT_nvnCommandBufferSetTiledCacheTileSize)fn)(&cmd->native, (int32_t)r[1], (int32_t)r[2]); break;
    case SLOT_nvnCommandBufferSetSubpixelPrecisionBias:
        ((NVNT_nvnCommandBufferSetSubpixelPrecisionBias)fn)(&cmd->native, (int32_t)r[1], (int32_t)r[2]); break;
    case SLOT_nvnCommandBufferDiscardDepthStencil:
        ((NVNT_nvnCommandBufferDiscardDepthStencil)fn)(&cmd->native); break;
    case SLOT_nvnCommandBufferResolveDepthBuffer:
        ((NVNT_nvnCommandBufferResolveDepthBuffer)fn)(&cmd->native); break;
    case SLOT_nvnCommandBufferSetInnerTessellationLevels: {
        const float *lv = object(b, r[1], 8, 4, 0);
        if (!lv) return -1;
        ((NVNT_nvnCommandBufferSetInnerTessellationLevels)fn)(&cmd->native, lv);
        break;
    }
    case SLOT_nvnCommandBufferSetOuterTessellationLevels: {
        const float *lv = object(b, r[1], 16, 4, 0);
        if (!lv) return -1;
        ((NVNT_nvnCommandBufferSetOuterTessellationLevels)fn)(&cmd->native, lv);
        break;
    }
    case SLOT_nvnCommandBufferBindCoverageModulationTable: {
        const float *tbl = r[1] ? object(b, r[1], 64, 4, 0) : NULL;
        if (r[1] && !tbl) return -1;
        ((NVNT_nvnCommandBufferBindCoverageModulationTable)fn)(&cmd->native, tbl);
        break;
    }
    // ---------- Draws and compute dispatch ----------
    case SLOT_nvnCommandBufferDrawArrays:
        ((NVNT_nvnCommandBufferDrawArrays)fn)(&cmd->native, (NVNdrawPrimitive)r[1], (int32_t)r[2], (int32_t)r[3]);
        break;
    case SLOT_nvnCommandBufferDrawArraysInstanced: {
        uint32_t base_i = 0, count_i = 0;
        if (!stack_u32(b, r, 0, &base_i) || !stack_u32(b, r, 4, &count_i)) return -1;
        ((NVNT_nvnCommandBufferDrawArraysInstanced)fn)(&cmd->native, (NVNdrawPrimitive)r[1],
            (int32_t)r[2], (int32_t)r[3], (int32_t)base_i, (int32_t)count_i);
        break;
    }
    case SLOT_nvnCommandBufferDrawElements: {
        uint64_t gib = 0, hib = 0;
        if (!stack_u64(b, r, 0, &gib) || !translate_gpu_addr(b, gib, 0, &hib)) return -1;
        ((NVNT_nvnCommandBufferDrawElements)fn)(&cmd->native, (NVNdrawPrimitive)r[1],
            (NVNindexType)r[2], (int32_t)r[3], hib);
        break;
    }
    case SLOT_nvnCommandBufferDrawElementsBaseVertex: {
        uint64_t gib = 0, hib = 0;
        uint32_t base_v = 0;
        if (!stack_u64(b, r, 0, &gib) || !stack_u32(b, r, 8, &base_v) ||
            !translate_gpu_addr(b, gib, 0, &hib)) return -1;
        ((NVNT_nvnCommandBufferDrawElementsBaseVertex)fn)(&cmd->native, (NVNdrawPrimitive)r[1],
            (NVNindexType)r[2], (int32_t)r[3], hib, (int32_t)base_v);
        break;
    }
    case SLOT_nvnCommandBufferDrawElementsInstanced: {
        uint64_t gib = 0, hib = 0;
        uint32_t base_v = 0, base_i = 0, count_i = 0;
        if (!stack_u64(b, r, 0, &gib) || !stack_u32(b, r, 8, &base_v) ||
            !stack_u32(b, r, 12, &base_i) || !stack_u32(b, r, 16, &count_i) ||
            !translate_gpu_addr(b, gib, 0, &hib)) return -1;
        ((NVNT_nvnCommandBufferDrawElementsInstanced)fn)(&cmd->native, (NVNdrawPrimitive)r[1],
            (NVNindexType)r[2], (int32_t)r[3], hib, (int32_t)base_v, (int32_t)base_i, (int32_t)count_i);
        break;
    }
    case SLOT_nvnCommandBufferDrawArraysIndirect: {
        uint64_t gind = (uint64_t)r[2] | ((uint64_t)r[3] << 32), hind = 0;
        if (!translate_gpu_addr(b, gind, 0, &hind)) return -1;
        ((NVNT_nvnCommandBufferDrawArraysIndirect)fn)(&cmd->native, (NVNdrawPrimitive)r[1], hind);
        break;
    }
    case SLOT_nvnCommandBufferDrawElementsIndirect: {
        uint64_t gib = 0, gind = 0, hib = 0, hind = 0;
        if (!stack_u64(b, r, 0, &gib) || !stack_u64(b, r, 8, &gind) ||
            !translate_gpu_addr(b, gib, 0, &hib) || !translate_gpu_addr(b, gind, 0, &hind)) return -1;
        ((NVNT_nvnCommandBufferDrawElementsIndirect)fn)(&cmd->native, (NVNdrawPrimitive)r[1],
            (NVNindexType)r[2], hib, hind);
        break;
    }
    case SLOT_nvnCommandBufferDrawTexture: {
        uint64_t h = (uint64_t)r[2] | ((uint64_t)r[3] << 32);
        uint32_t d_addr = 0, s_addr = 0;
        if (!stack_u32(b, r, 0, &d_addr) || !stack_u32(b, r, 4, &s_addr)) return -1;
        const NVNdrawTextureRegion *dr = object(b, d_addr, sizeof *dr, 4, 0);
        const NVNdrawTextureRegion *sr = object(b, s_addr, sizeof *sr, 4, 0);
        if (!dr || !sr) return -1;
        ((NVNT_nvnCommandBufferDrawTexture)fn)(&cmd->native, h, dr, sr);
        break;
    }
    case SLOT_nvnCommandBufferDispatchCompute:
        ((NVNT_nvnCommandBufferDispatchCompute)fn)(&cmd->native, (int32_t)r[1], (int32_t)r[2], (int32_t)r[3]);
        break;
    case SLOT_nvnCommandBufferDispatchComputeIndirect: {
        uint64_t gind = (uint64_t)r[2] | ((uint64_t)r[3] << 32), hind = 0;
        if (!translate_gpu_addr(b, gind, 0, &hind)) return -1;
        ((NVNT_nvnCommandBufferDispatchComputeIndirect)fn)(&cmd->native, hind);
        break;
    }
    // ---------- Copies, updates, downsamples, syncs, events, counters, strides ----------
    case SLOT_nvnCommandBufferCopyBufferToTexture: {
        uint64_t gsrc = (uint64_t)r[2] | ((uint64_t)r[3] << 32), hsrc = 0;
        uint32_t dst_addr = 0, dv_addr = 0, reg_addr = 0, flags = 0;
        if (!stack_u32(b, r, 0, &dst_addr) || !stack_u32(b, r, 4, &dv_addr) ||
            !stack_u32(b, r, 8, &reg_addr) || !stack_u32(b, r, 12, &flags) ||
            !translate_gpu_addr(b, gsrc, 0, &hsrc)) return -1;
        A32Texture *dst = find_texture(b, dst_addr, wait);
        if (wait && wait->retry_writer) return A32_CALL_RETRY_WRLOCK;
        const NVNtextureView *dv = dv_addr ? object(b, dv_addr, sizeof(view_t), 4, 0) : NULL;
        const NVNcopyRegion *reg = object(b, reg_addr, sizeof *reg, 4, 0);
        if (!dst || (dv_addr && !dv) || !reg) return -1;
        ((NVNT_nvnCommandBufferCopyBufferToTexture)fn)(&cmd->native, hsrc, &dst->native, dv, reg, (int32_t)flags);
        break;
    }
    case SLOT_nvnCommandBufferCopyTextureToBuffer: {
        uint64_t gdst = 0, hdst = 0;
        uint32_t flags = 0;
        if (!stack_u64(b, r, 0, &gdst) || !stack_u32(b, r, 8, &flags) ||
            !translate_gpu_addr(b, gdst, 0, &hdst)) return -1;
        A32Texture *src = find_texture(b, r[1], wait);
        if (wait && wait->retry_writer) return A32_CALL_RETRY_WRLOCK;
        const NVNtextureView *sv = r[2] ? object(b, r[2], sizeof(view_t), 4, 0) : NULL;
        const NVNcopyRegion *reg = object(b, r[3], sizeof *reg, 4, 0);
        if (!src || (r[2] && !sv) || !reg) return -1;
        ((NVNT_nvnCommandBufferCopyTextureToBuffer)fn)(&cmd->native, &src->native, sv, reg, hdst, (int32_t)flags);
        break;
    }
    case SLOT_nvnCommandBufferCopyTextureToTexture: {
        uint32_t dst_addr = 0, dv_addr = 0, dr_addr = 0, flags = 0;
        if (!stack_u32(b, r, 0, &dst_addr) || !stack_u32(b, r, 4, &dv_addr) ||
            !stack_u32(b, r, 8, &dr_addr) || !stack_u32(b, r, 12, &flags)) return -1;
        A32Texture *src = find_texture(b, r[1], wait), *dst = find_texture(b, dst_addr, wait);
        if (wait && wait->retry_writer) return A32_CALL_RETRY_WRLOCK;
        const NVNtextureView *sv = r[2] ? object(b, r[2], sizeof(view_t), 4, 0) : NULL;
        const NVNtextureView *dv = dv_addr ? object(b, dv_addr, sizeof(view_t), 4, 0) : NULL;
        const NVNcopyRegion *sr = object(b, r[3], sizeof *sr, 4, 0);
        const NVNcopyRegion *dr = object(b, dr_addr, sizeof *dr, 4, 0);
        if (!src || !dst || (r[2] && !sv) || (dv_addr && !dv) || !sr || !dr) return -1;
        ((NVNT_nvnCommandBufferCopyTextureToTexture)fn)(&cmd->native, &src->native, sv, sr,
            &dst->native, dv, dr, (int32_t)flags);
        break;
    }
    case SLOT_nvnCommandBufferCopyBufferToBuffer: {
        uint64_t gsrc = (uint64_t)r[2] | ((uint64_t)r[3] << 32), gdst = 0, hsrc = 0, hdst = 0;
        uint32_t sz = 0, flags = 0;
        if (!stack_u64(b, r, 0, &gdst) || !stack_u32(b, r, 8, &sz) || !stack_u32(b, r, 12, &flags) ||
            !translate_gpu_addr(b, gsrc, sz, &hsrc) || !translate_gpu_addr(b, gdst, sz, &hdst)) return -1;
        ((NVNT_nvnCommandBufferCopyBufferToBuffer)fn)(&cmd->native, hsrc, hdst, (size_t)sz, (int32_t)flags);
        break;
    }
    case SLOT_nvnCommandBufferUpdateUniformBuffer: {
        uint64_t gbuf = (uint64_t)r[2] | ((uint64_t)r[3] << 32), hbuf = 0;
        uint32_t bsz = 0, off = 0, usz = 0, d_addr = 0;
        if (!stack_u32(b, r, 0, &bsz) || !stack_u32(b, r, 4, &off) ||
            !stack_u32(b, r, 8, &usz) || !stack_u32(b, r, 12, &d_addr) ||
            !translate_gpu_addr(b, gbuf, bsz, &hbuf)) return -1;
        const void *data = usz ? object(b, d_addr, usz, 1, 0) : NULL;
        if (usz && !data) return -1;
        ((NVNT_nvnCommandBufferUpdateUniformBuffer)fn)(&cmd->native, hbuf, (size_t)bsz,
            (ptrdiff_t)(int32_t)off, (size_t)usz, data);
        break;
    }
    case SLOT_nvnCommandBufferDownsample:
    case SLOT_nvnCommandBufferTiledDownsample: {
        A32Texture *src = find_texture(b, r[1], wait), *dst = find_texture(b, r[2], wait);
        if (wait && wait->retry_writer) return A32_CALL_RETRY_WRLOCK;
        if (!src || !dst) return -1;
        if (id == SLOT_nvnCommandBufferDownsample)
            ((NVNT_nvnCommandBufferDownsample)fn)(&cmd->native, &src->native, &dst->native);
        else
            ((NVNT_nvnCommandBufferTiledDownsample)fn)(&cmd->native, &src->native, &dst->native);
        break;
    }
    case SLOT_nvnCommandBufferDownsampleTextureView:
    case SLOT_nvnCommandBufferTiledDownsampleTextureView: {
        uint32_t dv_addr = 0;
        if (!stack_u32(b, r, 0, &dv_addr)) return -1;
        A32Texture *src = find_texture(b, r[1], wait), *dst = find_texture(b, r[3], wait);
        if (wait && wait->retry_writer) return A32_CALL_RETRY_WRLOCK;
        const NVNtextureView *sv = r[2] ? object(b, r[2], sizeof(view_t), 4, 0) : NULL;
        const NVNtextureView *dv = dv_addr ? object(b, dv_addr, sizeof(view_t), 4, 0) : NULL;
        if (!src || !dst || (r[2] && !sv) || (dv_addr && !dv)) return -1;
        if (id == SLOT_nvnCommandBufferDownsampleTextureView)
            ((NVNT_nvnCommandBufferDownsampleTextureView)fn)(&cmd->native, &src->native, sv, &dst->native, dv);
        else
            ((NVNT_nvnCommandBufferTiledDownsampleTextureView)fn)(&cmd->native, &src->native, sv, &dst->native, dv);
        break;
    }
    case SLOT_nvnCommandBufferFenceSync: {
        A32Sync *s = find_sync(b, r[1]);
        if (!s) return -1;
        ((NVNT_nvnCommandBufferFenceSync)fn)(&cmd->native, &s->native, (NVNsyncCondition)r[2], (int32_t)r[3]);
        break;
    }
    case SLOT_nvnCommandBufferWaitSync: {
        A32Sync *s = find_sync(b, r[1]);
        if (!s) return -1;
        ((NVNT_nvnCommandBufferWaitSync)fn)(&cmd->native, &s->native);
        break;
    }
    case SLOT_nvnCommandBufferWaitEvent: {
        A32Event *e = find_event(b, r[1]);
        if (!e) return -1;
        ((NVNT_nvnCommandBufferWaitEvent)fn)(&cmd->native, &e->native, (NVNeventWaitMode)r[2], r[3]);
        break;
    }
    case SLOT_nvnCommandBufferSignalEvent: {
        uint32_t flags = 0, val = 0;
        if (!stack_u32(b, r, 0, &flags) || !stack_u32(b, r, 4, &val)) return -1;
        A32Event *e = find_event(b, r[1]);
        if (!e) return -1;
        ((NVNT_nvnCommandBufferSignalEvent)fn)(&cmd->native, &e->native, (NVNeventSignalMode)r[2],
            (NVNeventSignalLocation)r[3], (int32_t)flags, val);
        break;
    }
    case SLOT_nvnCommandBufferReportCounter:
    case SLOT_nvnCommandBufferReportValue:
    case SLOT_nvnCommandBufferSetRenderEnableConditional: {
        uint64_t gaddr = (uint64_t)r[2] | ((uint64_t)r[3] << 32), haddr = 0;
        if (!translate_gpu_addr(b, gaddr, 0, &haddr)) return -1;
        if (id == SLOT_nvnCommandBufferReportCounter)
            ((NVNT_nvnCommandBufferReportCounter)fn)(&cmd->native, (NVNcounterType)r[1], haddr);
        else if (id == SLOT_nvnCommandBufferReportValue)
            ((NVNT_nvnCommandBufferReportValue)fn)(&cmd->native, r[1], haddr);
        else
            ((NVNT_nvnCommandBufferSetRenderEnableConditional)fn)(&cmd->native,
                (NVNconditionalRenderMode)r[1], haddr);
        break;
    }
    case SLOT_nvnCommandBufferSetCopyRowStride:
        ((NVNT_nvnCommandBufferSetCopyRowStride)fn)(&cmd->native, (ptrdiff_t)(int32_t)r[1]); break;
    case SLOT_nvnCommandBufferSetCopyImageStride:
        ((NVNT_nvnCommandBufferSetCopyImageStride)fn)(&cmd->native, (ptrdiff_t)(int32_t)r[1]); break;
    case SLOT_nvnCommandBufferGetCopyRowStride:
        r[0] = (uint32_t)((NVNT_nvnCommandBufferGetCopyRowStride)fn)(&cmd->native); break;
    case SLOT_nvnCommandBufferGetCopyImageStride:
        r[0] = (uint32_t)((NVNT_nvnCommandBufferGetCopyImageStride)fn)(&cmd->native); break;
    case SLOT_nvnCommandBufferSaveZCullData:
    case SLOT_nvnCommandBufferRestoreZCullData: {
        uint64_t gaddr = (uint64_t)r[2] | ((uint64_t)r[3] << 32), haddr = 0;
        uint32_t sz = 0;
        if (!stack_u32(b, r, 0, &sz) || !translate_gpu_addr(b, gaddr, sz, &haddr)) return -1;
        if (id == SLOT_nvnCommandBufferSaveZCullData)
            ((NVNT_nvnCommandBufferSaveZCullData)fn)(&cmd->native, haddr, (size_t)sz);
        else
            ((NVNT_nvnCommandBufferRestoreZCullData)fn)(&cmd->native, haddr, (size_t)sz);
        break;
    }
    case SLOT_nvnCommandBufferBeginTransformFeedback:
    case SLOT_nvnCommandBufferEndTransformFeedback:
    case SLOT_nvnCommandBufferPauseTransformFeedback:
    case SLOT_nvnCommandBufferResumeTransformFeedback: {
        uint64_t gaddr = (uint64_t)r[2] | ((uint64_t)r[3] << 32), haddr = 0;
        if (!translate_gpu_addr(b, gaddr, 0, &haddr)) return -1;
        if (id == SLOT_nvnCommandBufferBeginTransformFeedback)
            ((NVNT_nvnCommandBufferBeginTransformFeedback)fn)(&cmd->native, haddr);
        else if (id == SLOT_nvnCommandBufferEndTransformFeedback)
            ((NVNT_nvnCommandBufferEndTransformFeedback)fn)(&cmd->native, haddr);
        else if (id == SLOT_nvnCommandBufferPauseTransformFeedback)
            ((NVNT_nvnCommandBufferPauseTransformFeedback)fn)(&cmd->native, haddr);
        else
            ((NVNT_nvnCommandBufferResumeTransformFeedback)fn)(&cmd->native, haddr);
        break;
    }
    case SLOT_nvnCommandBufferDrawTransformFeedback: {
        uint64_t gaddr = (uint64_t)r[2] | ((uint64_t)r[3] << 32), haddr = 0;
        if (!translate_gpu_addr(b, gaddr, 0, &haddr)) return -1;
        ((NVNT_nvnCommandBufferDrawTransformFeedback)fn)(&cmd->native, (NVNdrawPrimitive)r[1], haddr);
        break;
    }
    default: return -2;
    }
    // Count only commands that made it through validation and recording.
    if (b->diag_presents < A32_DIAG_LIMIT) switch (id) {
    case SLOT_nvnCommandBufferDrawArrays: case SLOT_nvnCommandBufferDrawArraysInstanced:
    case SLOT_nvnCommandBufferDrawElements: case SLOT_nvnCommandBufferDrawElementsBaseVertex:
    case SLOT_nvnCommandBufferDrawElementsInstanced: case SLOT_nvnCommandBufferDrawArraysIndirect:
    case SLOT_nvnCommandBufferDrawElementsIndirect: case SLOT_nvnCommandBufferDrawTexture:
    case SLOT_nvnCommandBufferDrawTransformFeedback:
        __atomic_fetch_add(&b->diag.draws, 1u, __ATOMIC_RELAXED);
        ++cmd->diag.direct;
        break;
    case SLOT_nvnCommandBufferEndRecording:
        __atomic_fetch_add(&b->diag.ends, 1u, __ATOMIC_RELAXED); break;
    case SLOT_nvnCommandBufferCallCommands:
        __atomic_fetch_add(&b->diag.calls, 1u, __ATOMIC_RELAXED); break;
    case SLOT_nvnCommandBufferCopyCommands:
        __atomic_fetch_add(&b->diag.copies, 1u, __ATOMIC_RELAXED); break;
    case SLOT_nvnCommandBufferSetRenderTargets:
        __atomic_fetch_add(&b->diag.rt, 1u, __ATOMIC_RELAXED); break;
    case SLOT_nvnCommandBufferBindTexture: case SLOT_nvnCommandBufferBindTextures:
    case SLOT_nvnCommandBufferBindImage: case SLOT_nvnCommandBufferBindImages:
        __atomic_fetch_add(&b->diag.binds, 1u, __ATOMIC_RELAXED); break;
    case SLOT_nvnCommandBufferBindProgram:
        __atomic_fetch_add(&b->diag.programs, 1u, __ATOMIC_RELAXED); break;
    case SLOT_nvnCommandBufferSetRenderEnable:
        if (!r[1]) __atomic_fetch_add(&b->diag.disable, 1u, __ATOMIC_RELAXED);
        break;
    case SLOT_nvnCommandBufferSetRenderEnableConditional:
        __atomic_fetch_add(&b->diag.conditional, 1u, __ATOMIC_RELAXED); break;
    }
    return 1;
}

// Translate a guest GPU buffer address (32-bit pool storage + offset for regular pools,
// or synthetic 64-bit vgpu_base + offset for virtual pools) back into PN's 64-bit host address.
static int translate_gpu_addr_impl(A32Bindings *b, uint64_t guest_addr, uint64_t size, uint64_t *host_out) {
    if (!guest_addr) { *host_out = 0; return 1; }
    if (guest_addr <= UINT32_MAX && size <= UINT32_MAX && b->reg_pool_count) {
        uint32_t g = (uint32_t)guest_addr;
        unsigned lo = 0, hi = b->reg_pool_count;
        while (lo < hi) {
            unsigned mid = lo + (hi - lo) / 2u;
            if (b->reg_pools[mid].storage <= g) lo = mid + 1u;
            else hi = mid;
        }
        for (unsigned i = lo; i > 0; ) {
            const A32PoolSpan *e = &b->reg_pools[--i];
            if (g >= e->storage && g - e->storage <= e->bytes &&
                size <= e->bytes - (g - e->storage)) {
                *host_out = (uintptr_t)(e->host_base + (g - e->storage));
                return 1;
            }
        }
    }
    for (A32Pool *p = b->virtual_pools; p; p = p->virt_next) {
        if (guest_addr >= p->vgpu_base && guest_addr - p->vgpu_base <= p->bytes &&
            size <= p->bytes - (guest_addr - p->vgpu_base)) {
            NVNT_nvnMemoryPoolGetBufferAddress get_addr =
                (NVNT_nvnMemoryPoolGetBufferAddress)b->nvn[SLOT_nvnMemoryPoolGetBufferAddress];
            if (!get_addr) return 0;
            uint64_t native_base = get_addr(&p->native);
            if (!native_base) return 0;
            *host_out = native_base + (guest_addr - p->vgpu_base);
            __atomic_store_n(&p->vaddr_used, 1, __ATOMIC_RELAXED);
            if (b->diag_presents < A32_DIAG_LIMIT)
                __atomic_fetch_add(&b->diag.virtual_hits, 1u, __ATOMIC_RELAXED);
            return 1;
        }
    }
    return 0;
}

static int translate_gpu_addr(A32Bindings *b, uint64_t guest_addr, uint64_t size, uint64_t *host_out) {
    if (b->diag_presents >= A32_DIAG_LIMIT) return translate_gpu_addr_impl(b, guest_addr, size, host_out);
    uint64_t start = lookup_ns();
    int ok = translate_gpu_addr_impl(b, guest_addr, size, host_out);
    __atomic_fetch_add(&b->diag.translate_ns, lookup_ns() - start, __ATOMIC_RELAXED);
    __atomic_fetch_add(&b->diag.translations, 1u, __ATOMIC_RELAXED);
    return ok;
}

static int translate_shader_stage(A32Bindings *b, uint64_t gdata, uint32_t gctl, NVNshaderData *out) {
    const void *hctl = NULL;
    uint32_t ncode = 0;
    if (gctl) {
        const uint8_t *hdr = object(b, gctl, 0x48, 1, 0);
        if (!hdr) return 0;
        uint32_t need_ctl;
        if (rd(hdr) == 0x98761234u && rd(hdr + 4) == 0xc9u) {
            need_ctl = 0x48;
            ncode = rd(hdr + 0x44);
        } else {
            const uint8_t *c = object(b, gctl, 0x708, 1, 0);
            if (!c) return 0;
            uint32_t own = rd(c + 0x20);
            ncode = rd(c + 0x704);
            need_ctl = own >= 0x760 && own < 0x880 ? own : 0x880;
        }
        hctl = object(b, gctl, need_ctl, 1, 0);
        if (!hctl) return 0;
    }
    uint64_t code_sz = (ncode && ncode < (1u << 24)) ? ncode : 0;
    uint64_t hdata = 0;
    if (!translate_gpu_addr(b, gdata, code_sz, &hdata)) return 0;
    out->data = hdata;
    out->control = hctl;
    return 1;
}

static int init_program(A32Bindings *b, void *fn, uint32_t *r) {
    A32Device *dev = find_device(b, r[1]);
    if (!dev || !object(b, r[0], sizeof(prog_t), 4, 1)) return -1;
    detach_stack_overlaps(b, r[0], sizeof(prog_t));
    if (object_overlaps(b, r[0], sizeof(prog_t))) return -1;
    if (b->program_count >= 32768) { r[0] = 0; return 1; }
    NVNT_nvnProgramFinalize finish = (NVNT_nvnProgramFinalize)pool_proc(b, SLOT_nvnProgramFinalize);
    if (!finish) return -2;
    if (!b->program_buckets) {
        b->program_buckets = calloc(A32_HASH_BUCKETS, sizeof *b->program_buckets);
        if (!b->program_buckets) { r[0] = 0; return 1; }
    }
    A32Program *p = calloc(1, sizeof *p);
    if (!p) { r[0] = 0; return 1; }
    p->device = dev;
    p->addr = r[0];
    p->finish = finish;
    r[0] = ((NVNT_nvnProgramInitialize)fn)(&p->native, &dev->native);
    if (b->program_logs++ < 8 || !r[0])
        fprintf(stderr, "[a32] nvnProgramInitialize returned %u\n", r[0]);
    if (!r[0]) { free(p); return 1; }
    p->token = ++b->obj_serial;
    stamp_guest(b, p->addr, A32_MAGIC_PRG, p->token);
    p->next = b->programs;
    b->programs = p;
    unsigned bk = prog_bucket(p->addr);
    p->hash_next = b->program_buckets[bk];
    b->program_buckets[bk] = p;
    ++dev->children;
    ++b->program_count;
    return 1;
}

typedef struct { NVNbufferAddress data; const void *control; uint64_t ext; } A32ShaderDataExt;

static int program_call(A32Bindings *b, unsigned id, void *fn, uint32_t *r) {
    if (id == SLOT_nvnProgramFinalize) {
        uint64_t tok = read_stamp(b, r[0], A32_MAGIC_PRG);
        A32Program **link = &b->programs;
        while (*link && (*link)->addr != r[0] && (!tok || (*link)->token != tok)) link = &(*link)->next;
        if (!*link) return -1;
        stamp_guest(b, r[0], 0, 0);
        if ((*link)->addr && (*link)->addr != r[0]) stamp_guest(b, (*link)->addr, 0, 0);
        release_program(b, link);
        return 1;
    }
    A32Program *p = find_program(b, r[0]);
    if (!p) return -1;
    switch (id) {
    case SLOT_nvnProgramSetDebugLabel:
        ((NVNT_nvnProgramSetDebugLabel)fn)(&p->native, NULL);
        break;
    case SLOT_nvnProgramSetShaders:
    case SLOT_nvnProgramSetShadersExt: {
        int ext = id == SLOT_nvnProgramSetShadersExt;
        int32_t n = (int32_t)r[1];
        if (n < 0 || n > 6) { r[0] = 0; break; }
        /* On ARM32, both NVNshaderData ({u64 data, u32 control, u32 pad}) and
         * NVNshaderDataExt ({u64 data, u32 control, u32 ext_ptr}) are 16 bytes. */
        uint32_t stride = 16u;
        const uint8_t *src = n ? object(b, r[2], (uint32_t)n * stride, 4, 0) : NULL;
        if (n && !src) return -1;
        NVNshaderData host_sd[6] = {{0}};
        A32ShaderDataExt host_ext[6] = {{0}};
        for (int i = 0; i < n; ++i) {
            const uint8_t *e = src + (uint32_t)i * stride;
            uint64_t gdata = (uint64_t)rd(e) | ((uint64_t)rd(e + 4) << 32);
            uint32_t gctl = rd(e + 8);
            if (!translate_shader_stage(b, gdata, gctl, &host_sd[i])) {
                fprintf(stderr, "[a32] %s stage %d/%d bad gdata=0x%llx gctl=0x%x words: %x %x %x %x | %x %x %x %x\n",
                        names[id], i, n, (unsigned long long)gdata, gctl,
                        rd(src), rd(src + 4), rd(src + 8), rd(src + 12),
                        n > 1 ? rd(src + 16) : 0, n > 1 ? rd(src + 20) : 0,
                        n > 1 ? rd(src + 24) : 0, n > 1 ? rd(src + 28) : 0);
                return -1;
            }
            if (ext) {
                host_ext[i].data = host_sd[i].data;
                host_ext[i].control = host_sd[i].control;
                host_ext[i].ext = (uint64_t)rd(e + 12);
            }
        }
        r[0] = ext ? ((NVNboolean (*)(NVNprogram *, int, const A32ShaderDataExt *))fn)(&p->native, n, host_ext)
                   : ((NVNT_nvnProgramSetShaders)fn)(&p->native, n, host_sd);
        if (b->program_logs++ < 16 || !r[0])
            fprintf(stderr, "[a32] %s n %d returned %u\n", names[id], n, r[0]);
        break;
    }
    case SLOT_nvnProgramSetSampleShading:
        r[0] = ((NVNboolean (*)(NVNprogram *, int))fn)(&p->native, (int32_t)r[1]);
        break;
    case SLOT_nvnProgramSetSubroutineLinkage: {
        int32_t n = (int32_t)r[1];
        if (n < 0 || n > 64) return -1;
        NVNsubroutineLinkageMapPtr maps[64] = {0};
        if (n) {
            const uint32_t *gmaps = object(b, r[2], (uint32_t)n * 4u, 4, 0);
            if (!gmaps) return -1;
            for (int i = 0; i < n; ++i) {
                if (gmaps[i]) {
                    maps[i] = object(b, gmaps[i], 4, 4, 0);
                    if (!maps[i]) return -1;
                }
            }
        }
        r[0] = ((NVNT_nvnProgramSetSubroutineLinkage)fn)(&p->native, n, n ? maps : NULL);
        break;
    }
    default: return -2;
    }
    return 1;
}

static int blend_state_call(A32Bindings *b, unsigned id, void *fn, uint32_t *r) {
    int write = id == SLOT_nvnBlendStateSetDefaults || id == SLOT_nvnBlendStateSetBlendTarget ||
                id == SLOT_nvnBlendStateSetBlendFunc || id == SLOT_nvnBlendStateSetBlendEquation ||
                id == SLOT_nvnBlendStateSetAdvancedMode || id == SLOT_nvnBlendStateSetAdvancedOverlap ||
                id == SLOT_nvnBlendStateSetAdvancedPremultipliedSrc ||
                id == SLOT_nvnBlendStateSetAdvancedNormalizedDst;
    void *guest = object(b, r[0], sizeof(NVNblendState), 4, write);
    if (!guest) return -1;
    _Alignas(8) NVNblendState tmp;
    memcpy(&tmp, guest, sizeof tmp);
    switch (id) {
    case SLOT_nvnBlendStateSetDefaults:
        ((NVNT_nvnBlendStateSetDefaults)fn)(&tmp); break;
    case SLOT_nvnBlendStateSetBlendTarget:
        ((NVNT_nvnBlendStateSetBlendTarget)fn)(&tmp, (int32_t)r[1]); break;
    case SLOT_nvnBlendStateSetBlendFunc: {
        uint32_t da = 0;
        if (!stack_u32(b, r, 0, &da)) return -1;
        ((NVNT_nvnBlendStateSetBlendFunc)fn)(&tmp, (NVNblendFunc)r[1], (NVNblendFunc)r[2],
                                             (NVNblendFunc)r[3], (NVNblendFunc)da);
        break;
    }
    case SLOT_nvnBlendStateSetBlendEquation:
        ((NVNT_nvnBlendStateSetBlendEquation)fn)(&tmp, (NVNblendEquation)r[1], (NVNblendEquation)r[2]); break;
    case SLOT_nvnBlendStateSetAdvancedMode:
        ((NVNT_nvnBlendStateSetAdvancedMode)fn)(&tmp, (NVNblendAdvancedMode)r[1]); break;
    case SLOT_nvnBlendStateSetAdvancedOverlap:
        ((NVNT_nvnBlendStateSetAdvancedOverlap)fn)(&tmp, (NVNblendAdvancedOverlap)r[1]); break;
    case SLOT_nvnBlendStateSetAdvancedPremultipliedSrc:
        ((NVNT_nvnBlendStateSetAdvancedPremultipliedSrc)fn)(&tmp, r[1]); break;
    case SLOT_nvnBlendStateSetAdvancedNormalizedDst:
        ((NVNT_nvnBlendStateSetAdvancedNormalizedDst)fn)(&tmp, r[1]); break;
    case SLOT_nvnBlendStateGetBlendTarget:
        r[0] = (uint32_t)((NVNT_nvnBlendStateGetBlendTarget)fn)(&tmp); break;
    case SLOT_nvnBlendStateGetBlendFunc: {
        uint32_t da_addr = 0;
        if (!stack_u32(b, r, 0, &da_addr)) return -1;
        NVNblendFunc *sr = r[1] ? object(b, r[1], 4, 4, 1) : NULL;
        NVNblendFunc *dr = r[2] ? object(b, r[2], 4, 4, 1) : NULL;
        NVNblendFunc *sa = r[3] ? object(b, r[3], 4, 4, 1) : NULL;
        NVNblendFunc *da = da_addr ? object(b, da_addr, 4, 4, 1) : NULL;
        if ((r[1] && !sr) || (r[2] && !dr) || (r[3] && !sa) || (da_addr && !da)) return -1;
        ((NVNT_nvnBlendStateGetBlendFunc)fn)(&tmp, sr, dr, sa, da);
        break;
    }
    case SLOT_nvnBlendStateGetBlendEquation: {
        NVNblendEquation *er = r[1] ? object(b, r[1], 4, 4, 1) : NULL;
        NVNblendEquation *ea = r[2] ? object(b, r[2], 4, 4, 1) : NULL;
        if ((r[1] && !er) || (r[2] && !ea)) return -1;
        ((NVNT_nvnBlendStateGetBlendEquation)fn)(&tmp, er, ea);
        break;
    }
    case SLOT_nvnBlendStateGetAdvancedMode:
        r[0] = (uint32_t)((NVNT_nvnBlendStateGetAdvancedMode)fn)(&tmp); break;
    case SLOT_nvnBlendStateGetAdvancedOverlap:
        r[0] = (uint32_t)((NVNT_nvnBlendStateGetAdvancedOverlap)fn)(&tmp); break;
    case SLOT_nvnBlendStateGetAdvancedPremultipliedSrc:
        r[0] = ((NVNT_nvnBlendStateGetAdvancedPremultipliedSrc)fn)(&tmp); break;
    case SLOT_nvnBlendStateGetAdvancedNormalizedDst:
        r[0] = ((NVNT_nvnBlendStateGetAdvancedNormalizedDst)fn)(&tmp); break;
    default: return -2;
    }
    if (write) memcpy(guest, &tmp, sizeof tmp);
    return 1;
}

static int color_state_call(A32Bindings *b, unsigned id, void *fn, uint32_t *r) {
    int write = id == SLOT_nvnColorStateSetDefaults || id == SLOT_nvnColorStateSetBlendEnable ||
                id == SLOT_nvnColorStateSetLogicOp || id == SLOT_nvnColorStateSetAlphaTest;
    NVNcolorState *s = object(b, r[0], sizeof *s, 4, write);
    if (!s) return -1;
    switch (id) {
    case SLOT_nvnColorStateSetDefaults: ((NVNT_nvnColorStateSetDefaults)fn)(s); break;
    case SLOT_nvnColorStateSetBlendEnable:
        ((NVNT_nvnColorStateSetBlendEnable)fn)(s, (int32_t)r[1], r[2]); break;
    case SLOT_nvnColorStateSetLogicOp:
        ((NVNT_nvnColorStateSetLogicOp)fn)(s, (NVNlogicOp)r[1]); break;
    case SLOT_nvnColorStateSetAlphaTest:
        ((NVNT_nvnColorStateSetAlphaTest)fn)(s, (NVNalphaFunc)r[1]); break;
    case SLOT_nvnColorStateGetBlendEnable:
        r[0] = ((NVNT_nvnColorStateGetBlendEnable)fn)(s, (int32_t)r[1]); break;
    case SLOT_nvnColorStateGetLogicOp:
        r[0] = (uint32_t)((NVNT_nvnColorStateGetLogicOp)fn)(s); break;
    case SLOT_nvnColorStateGetAlphaTest:
        r[0] = (uint32_t)((NVNT_nvnColorStateGetAlphaTest)fn)(s); break;
    default: return -2;
    }
    return 1;
}

static int channel_mask_state_call(A32Bindings *b, unsigned id, void *fn, uint32_t *r) {
    int write = id != SLOT_nvnChannelMaskStateGetChannelMask;
    NVNchannelMaskState *s = object(b, r[0], sizeof *s, 4, write);
    if (!s) return -1;
    switch (id) {
    case SLOT_nvnChannelMaskStateSetDefaults:
        ((NVNT_nvnChannelMaskStateSetDefaults)fn)(s); break;
    case SLOT_nvnChannelMaskStateSetChannelMask: {
        uint32_t bl = 0, al = 0;
        if (!stack_u32(b, r, 0, &bl) || !stack_u32(b, r, 4, &al)) return -1;
        ((NVNT_nvnChannelMaskStateSetChannelMask)fn)(s, (int32_t)r[1], r[2], r[3], bl, al);
        break;
    }
    case SLOT_nvnChannelMaskStateGetChannelMask: {
        uint32_t bl_addr = 0, al_addr = 0;
        if (!stack_u32(b, r, 0, &bl_addr) || !stack_u32(b, r, 4, &al_addr)) return -1;
        NVNboolean *cr = r[2] ? object(b, r[2], 1, 1, 1) : NULL;
        NVNboolean *cg = r[3] ? object(b, r[3], 1, 1, 1) : NULL;
        NVNboolean *cb = bl_addr ? object(b, bl_addr, 1, 1, 1) : NULL;
        NVNboolean *ca = al_addr ? object(b, al_addr, 1, 1, 1) : NULL;
        if ((r[2] && !cr) || (r[3] && !cg) || (bl_addr && !cb) || (al_addr && !ca)) return -1;
        ((NVNT_nvnChannelMaskStateGetChannelMask)fn)(s, (int32_t)r[1], cr, cg, cb, ca);
        break;
    }
    default: return -2;
    }
    return 1;
}

static int multisample_state_call(A32Bindings *b, unsigned id, void *fn, uint32_t *r) {
    int write = id == SLOT_nvnMultisampleStateSetDefaults ||
                id == SLOT_nvnMultisampleStateSetMultisampleEnable ||
                id == SLOT_nvnMultisampleStateSetSamples ||
                id == SLOT_nvnMultisampleStateSetAlphaToCoverageEnable ||
                id == SLOT_nvnMultisampleStateSetAlphaToCoverageDither ||
                id == SLOT_nvnMultisampleStateSetRasterSamples ||
                id == SLOT_nvnMultisampleStateSetCoverageModulationMode ||
                id == SLOT_nvnMultisampleStateSetCoverageToColorEnable ||
                id == SLOT_nvnMultisampleStateSetCoverageToColorOutput ||
                id == SLOT_nvnMultisampleStateSetSampleLocationsEnable ||
                id == SLOT_nvnMultisampleStateSetSampleLocationsGridEnable ||
                id == SLOT_nvnMultisampleStateSetSampleLocations;
    NVNmultisampleState *s = object(b, r[0], sizeof *s, 4, write);
    if (!s) return -1;
    switch (id) {
    case SLOT_nvnMultisampleStateSetDefaults: ((NVNT_nvnMultisampleStateSetDefaults)fn)(s); break;
    case SLOT_nvnMultisampleStateSetMultisampleEnable:
        ((NVNT_nvnMultisampleStateSetMultisampleEnable)fn)(s, r[1]); break;
    case SLOT_nvnMultisampleStateSetSamples:
        ((NVNT_nvnMultisampleStateSetSamples)fn)(s, (int32_t)r[1]); break;
    case SLOT_nvnMultisampleStateSetAlphaToCoverageEnable:
        ((NVNT_nvnMultisampleStateSetAlphaToCoverageEnable)fn)(s, r[1]); break;
    case SLOT_nvnMultisampleStateSetAlphaToCoverageDither:
        ((NVNT_nvnMultisampleStateSetAlphaToCoverageDither)fn)(s, r[1]); break;
    case SLOT_nvnMultisampleStateGetMultisampleEnable:
        r[0] = ((NVNT_nvnMultisampleStateGetMultisampleEnable)fn)(s); break;
    case SLOT_nvnMultisampleStateGetSamples:
        r[0] = (uint32_t)((NVNT_nvnMultisampleStateGetSamples)fn)(s); break;
    case SLOT_nvnMultisampleStateGetAlphaToCoverageEnable:
        r[0] = ((NVNT_nvnMultisampleStateGetAlphaToCoverageEnable)fn)(s); break;
    case SLOT_nvnMultisampleStateGetAlphaToCoverageDither:
        r[0] = ((NVNT_nvnMultisampleStateGetAlphaToCoverageDither)fn)(s); break;
    case SLOT_nvnMultisampleStateSetRasterSamples:
        ((NVNT_nvnMultisampleStateSetRasterSamples)fn)(s, (int32_t)r[1]); break;
    case SLOT_nvnMultisampleStateGetRasterSamples:
        r[0] = (uint32_t)((NVNT_nvnMultisampleStateGetRasterSamples)fn)(s); break;
    case SLOT_nvnMultisampleStateSetCoverageModulationMode:
        ((NVNT_nvnMultisampleStateSetCoverageModulationMode)fn)(s, (NVNcoverageModulationMode)r[1]); break;
    case SLOT_nvnMultisampleStateGetCoverageModulationMode:
        r[0] = (uint32_t)((NVNT_nvnMultisampleStateGetCoverageModulationMode)fn)(s); break;
    case SLOT_nvnMultisampleStateSetCoverageToColorEnable:
        ((NVNT_nvnMultisampleStateSetCoverageToColorEnable)fn)(s, r[1]); break;
    case SLOT_nvnMultisampleStateGetCoverageToColorEnable:
        r[0] = ((NVNT_nvnMultisampleStateGetCoverageToColorEnable)fn)(s); break;
    case SLOT_nvnMultisampleStateSetCoverageToColorOutput:
        ((NVNT_nvnMultisampleStateSetCoverageToColorOutput)fn)(s, (int32_t)r[1]); break;
    case SLOT_nvnMultisampleStateGetCoverageToColorOutput:
        r[0] = (uint32_t)((NVNT_nvnMultisampleStateGetCoverageToColorOutput)fn)(s); break;
    case SLOT_nvnMultisampleStateSetSampleLocationsEnable:
        ((NVNT_nvnMultisampleStateSetSampleLocationsEnable)fn)(s, r[1]); break;
    case SLOT_nvnMultisampleStateGetSampleLocationsEnable:
        r[0] = ((NVNT_nvnMultisampleStateGetSampleLocationsEnable)fn)(s); break;
    case SLOT_nvnMultisampleStateGetSampleLocationsGrid: {
        int *w = r[1] ? object(b, r[1], 4, 4, 1) : NULL;
        int *h = r[2] ? object(b, r[2], 4, 4, 1) : NULL;
        if ((r[1] && !w) || (r[2] && !h)) return -1;
        ((NVNT_nvnMultisampleStateGetSampleLocationsGrid)fn)(s, w, h);
        break;
    }
    case SLOT_nvnMultisampleStateSetSampleLocationsGridEnable:
        ((NVNT_nvnMultisampleStateSetSampleLocationsGridEnable)fn)(s, r[1]); break;
    case SLOT_nvnMultisampleStateGetSampleLocationsGridEnable:
        r[0] = ((NVNT_nvnMultisampleStateGetSampleLocationsGridEnable)fn)(s); break;
    case SLOT_nvnMultisampleStateSetSampleLocations: {
        int32_t count = (int32_t)r[2];
        if (count < 0 || count > 64) return -1;
        const float *vals = (count && r[3]) ? object(b, r[3], (uint32_t)count * 8u, 4, 0) : NULL;
        if (count && r[3] && !vals) return -1;
        ((NVNT_nvnMultisampleStateSetSampleLocations)fn)(s, (int32_t)r[1], count, vals);
        break;
    }
    default: return -2;
    }
    return 1;
}

static int polygon_state_call(A32Bindings *b, unsigned id, void *fn, uint32_t *r) {
    int write = id == SLOT_nvnPolygonStateSetDefaults || id == SLOT_nvnPolygonStateSetCullFace ||
                id == SLOT_nvnPolygonStateSetFrontFace || id == SLOT_nvnPolygonStateSetPolygonMode ||
                id == SLOT_nvnPolygonStateSetPolygonOffsetEnables;
    NVNpolygonState *s = object(b, r[0], sizeof *s, 4, write);
    if (!s) return -1;
    switch (id) {
    case SLOT_nvnPolygonStateSetDefaults: ((NVNT_nvnPolygonStateSetDefaults)fn)(s); break;
    case SLOT_nvnPolygonStateSetCullFace: ((NVNT_nvnPolygonStateSetCullFace)fn)(s, (NVNface)r[1]); break;
    case SLOT_nvnPolygonStateSetFrontFace: ((NVNT_nvnPolygonStateSetFrontFace)fn)(s, (NVNfrontFace)r[1]); break;
    case SLOT_nvnPolygonStateSetPolygonMode:
        ((NVNT_nvnPolygonStateSetPolygonMode)fn)(s, (NVNpolygonMode)r[1]); break;
    case SLOT_nvnPolygonStateSetPolygonOffsetEnables:
        ((NVNT_nvnPolygonStateSetPolygonOffsetEnables)fn)(s, (int32_t)r[1]); break;
    case SLOT_nvnPolygonStateGetCullFace: r[0] = (uint32_t)((NVNT_nvnPolygonStateGetCullFace)fn)(s); break;
    case SLOT_nvnPolygonStateGetFrontFace: r[0] = (uint32_t)((NVNT_nvnPolygonStateGetFrontFace)fn)(s); break;
    case SLOT_nvnPolygonStateGetPolygonMode: r[0] = (uint32_t)((NVNT_nvnPolygonStateGetPolygonMode)fn)(s); break;
    case SLOT_nvnPolygonStateGetPolygonOffsetEnables:
        r[0] = (uint32_t)((NVNT_nvnPolygonStateGetPolygonOffsetEnables)fn)(s); break;
    default: return -2;
    }
    return 1;
}

static int depth_stencil_state_call(A32Bindings *b, unsigned id, void *fn, uint32_t *r) {
    int write = id == SLOT_nvnDepthStencilStateSetDefaults ||
                id == SLOT_nvnDepthStencilStateSetDepthTestEnable ||
                id == SLOT_nvnDepthStencilStateSetDepthWriteEnable ||
                id == SLOT_nvnDepthStencilStateSetDepthFunc ||
                id == SLOT_nvnDepthStencilStateSetStencilTestEnable ||
                id == SLOT_nvnDepthStencilStateSetStencilFunc ||
                id == SLOT_nvnDepthStencilStateSetStencilOp;
    void *guest = object(b, r[0], sizeof(NVNdepthStencilState), 4, write);
    if (!guest) return -1;
    _Alignas(8) NVNdepthStencilState tmp;
    memcpy(&tmp, guest, sizeof tmp);
    switch (id) {
    case SLOT_nvnDepthStencilStateSetDefaults: ((NVNT_nvnDepthStencilStateSetDefaults)fn)(&tmp); break;
    case SLOT_nvnDepthStencilStateSetDepthTestEnable:
        ((NVNT_nvnDepthStencilStateSetDepthTestEnable)fn)(&tmp, r[1]); break;
    case SLOT_nvnDepthStencilStateSetDepthWriteEnable:
        ((NVNT_nvnDepthStencilStateSetDepthWriteEnable)fn)(&tmp, r[1]); break;
    case SLOT_nvnDepthStencilStateSetDepthFunc:
        ((NVNT_nvnDepthStencilStateSetDepthFunc)fn)(&tmp, (NVNdepthFunc)r[1]); break;
    case SLOT_nvnDepthStencilStateSetStencilTestEnable:
        ((NVNT_nvnDepthStencilStateSetStencilTestEnable)fn)(&tmp, r[1]); break;
    case SLOT_nvnDepthStencilStateSetStencilFunc:
        ((NVNT_nvnDepthStencilStateSetStencilFunc)fn)(&tmp, (NVNface)r[1], (NVNstencilFunc)r[2]); break;
    case SLOT_nvnDepthStencilStateSetStencilOp: {
        uint32_t zpass = 0;
        if (!stack_u32(b, r, 0, &zpass)) return -1;
        ((NVNT_nvnDepthStencilStateSetStencilOp)fn)(&tmp, (NVNface)r[1], (NVNstencilOp)r[2],
                                                    (NVNstencilOp)r[3], (NVNstencilOp)zpass);
        break;
    }
    case SLOT_nvnDepthStencilStateGetDepthTestEnable:
        r[0] = ((NVNT_nvnDepthStencilStateGetDepthTestEnable)fn)(&tmp); break;
    case SLOT_nvnDepthStencilStateGetDepthWriteEnable:
        r[0] = ((NVNT_nvnDepthStencilStateGetDepthWriteEnable)fn)(&tmp); break;
    case SLOT_nvnDepthStencilStateGetDepthFunc:
        r[0] = (uint32_t)((NVNT_nvnDepthStencilStateGetDepthFunc)fn)(&tmp); break;
    case SLOT_nvnDepthStencilStateGetStencilTestEnable:
        r[0] = ((NVNT_nvnDepthStencilStateGetStencilTestEnable)fn)(&tmp); break;
    case SLOT_nvnDepthStencilStateGetStencilFunc:
        r[0] = (uint32_t)((NVNT_nvnDepthStencilStateGetStencilFunc)fn)(&tmp, (NVNface)r[1]); break;
    case SLOT_nvnDepthStencilStateGetStencilOp: {
        uint32_t zpass_addr = 0;
        if (!stack_u32(b, r, 0, &zpass_addr)) return -1;
        NVNstencilOp *fail = r[2] ? object(b, r[2], 4, 4, 1) : NULL;
        NVNstencilOp *zfail = r[3] ? object(b, r[3], 4, 4, 1) : NULL;
        NVNstencilOp *zpass = zpass_addr ? object(b, zpass_addr, 4, 4, 1) : NULL;
        if ((r[2] && !fail) || (r[3] && !zfail) || (zpass_addr && !zpass)) return -1;
        ((NVNT_nvnDepthStencilStateGetStencilOp)fn)(&tmp, (NVNface)r[1], fail, zfail, zpass);
        break;
    }
    default: return -2;
    }
    if (write) memcpy(guest, &tmp, sizeof tmp);
    return 1;
}

static int vertex_attrib_state_call(A32Bindings *b, unsigned id, void *fn, uint32_t *r) {
    int write = id == SLOT_nvnVertexAttribStateSetDefaults ||
                id == SLOT_nvnVertexAttribStateSetFormat ||
                id == SLOT_nvnVertexAttribStateSetStreamIndex;
    NVNvertexAttribState *s = object(b, r[0], sizeof *s, 4, write);
    if (!s) return -1;
    switch (id) {
    case SLOT_nvnVertexAttribStateSetDefaults:
        ((NVNT_nvnVertexAttribStateSetDefaults)fn)(s); break;
    case SLOT_nvnVertexAttribStateSetFormat:
        ((NVNT_nvnVertexAttribStateSetFormat)fn)(s, (NVNformat)r[1], (ptrdiff_t)(int32_t)r[2]); break;
    case SLOT_nvnVertexAttribStateSetStreamIndex:
        ((NVNT_nvnVertexAttribStateSetStreamIndex)fn)(s, (int32_t)r[1]); break;
    case SLOT_nvnVertexAttribStateGetFormat: {
        NVNformat *fmt = r[1] ? object(b, r[1], 4, 4, 1) : NULL;
        int32_t *off_g = r[2] ? object(b, r[2], 4, 4, 1) : NULL;
        if ((r[1] && !fmt) || (r[2] && !off_g)) return -1;
        ptrdiff_t off_h = 0;
        ((NVNT_nvnVertexAttribStateGetFormat)fn)(s, fmt, off_g ? &off_h : NULL);
        if (off_g) *off_g = (int32_t)off_h;
        break;
    }
    case SLOT_nvnVertexAttribStateGetStreamIndex:
        r[0] = (uint32_t)((NVNT_nvnVertexAttribStateGetStreamIndex)fn)(s); break;
    default: return -2;
    }
    return 1;
}

static int vertex_stream_state_call(A32Bindings *b, unsigned id, void *fn, uint32_t *r) {
    int write = id == SLOT_nvnVertexStreamStateSetDefaults ||
                id == SLOT_nvnVertexStreamStateSetStride ||
                id == SLOT_nvnVertexStreamStateSetDivisor;
    void *guest = object(b, r[0], sizeof(NVNvertexStreamState), 4, write);
    if (!guest) return -1;
    _Alignas(8) NVNvertexStreamState tmp;
    memcpy(&tmp, guest, sizeof tmp);
    switch (id) {
    case SLOT_nvnVertexStreamStateSetDefaults:
        ((NVNT_nvnVertexStreamStateSetDefaults)fn)(&tmp); break;
    case SLOT_nvnVertexStreamStateSetStride:
        ((NVNT_nvnVertexStreamStateSetStride)fn)(&tmp, (ptrdiff_t)(int32_t)r[1]); break;
    case SLOT_nvnVertexStreamStateSetDivisor:
        ((NVNT_nvnVertexStreamStateSetDivisor)fn)(&tmp, (int32_t)r[1]); break;
    case SLOT_nvnVertexStreamStateGetStride:
        r[0] = (uint32_t)((NVNT_nvnVertexStreamStateGetStride)fn)(&tmp); break;
    case SLOT_nvnVertexStreamStateGetDivisor:
        r[0] = (uint32_t)((NVNT_nvnVertexStreamStateGetDivisor)fn)(&tmp); break;
    default: return -2;
    }
    if (write) memcpy(guest, &tmp, sizeof tmp);
    return 1;
}

// High frequency recording calls do not move command buffers in the LRU.
static int cmd_skips_lru(unsigned id) {
    switch (id) {
    case SLOT_nvnCommandBufferSetMemoryCallback:
    case SLOT_nvnCommandBufferSetMemoryCallbackData:
    case SLOT_nvnCommandBufferGetMemoryCallback:
    case SLOT_nvnCommandBufferGetMemoryCallbackData:
    case SLOT_nvnCommandBufferAddCommandMemory:
    case SLOT_nvnCommandBufferAddControlMemory:
    case SLOT_nvnCommandBufferGetCommandMemorySize:
    case SLOT_nvnCommandBufferGetCommandMemoryUsed:
    case SLOT_nvnCommandBufferGetCommandMemoryFree:
    case SLOT_nvnCommandBufferGetControlMemorySize:
    case SLOT_nvnCommandBufferGetControlMemoryUsed:
    case SLOT_nvnCommandBufferGetControlMemoryFree:
    case SLOT_nvnCommandBufferBeginRecording:
    case SLOT_nvnCommandBufferEndRecording:
    case SLOT_nvnCommandBufferBindBlendState: case SLOT_nvnCommandBufferBindChannelMaskState:
    case SLOT_nvnCommandBufferBindColorState: case SLOT_nvnCommandBufferBindMultisampleState:
    case SLOT_nvnCommandBufferBindPolygonState: case SLOT_nvnCommandBufferBindDepthStencilState:
    case SLOT_nvnCommandBufferBindVertexAttribState: case SLOT_nvnCommandBufferBindVertexStreamState:
    case SLOT_nvnCommandBufferBindProgram: case SLOT_nvnCommandBufferSetTexturePool:
    case SLOT_nvnCommandBufferSetSamplerPool: case SLOT_nvnCommandBufferSetShaderScratchMemory:
    case SLOT_nvnCommandBufferBindVertexBuffer: case SLOT_nvnCommandBufferBindVertexBuffers:
    case SLOT_nvnCommandBufferBindUniformBuffer: case SLOT_nvnCommandBufferBindUniformBuffers:
    case SLOT_nvnCommandBufferBindStorageBuffer: case SLOT_nvnCommandBufferBindStorageBuffers:
    case SLOT_nvnCommandBufferBindTransformFeedbackBuffer:
    case SLOT_nvnCommandBufferBindTransformFeedbackBuffers:
    case SLOT_nvnCommandBufferBindTexture: case SLOT_nvnCommandBufferBindTextures:
    case SLOT_nvnCommandBufferBindImage: case SLOT_nvnCommandBufferBindImages:
    case SLOT_nvnCommandBufferBindSeparateTexture: case SLOT_nvnCommandBufferBindSeparateSampler:
    case SLOT_nvnCommandBufferBindSeparateTextures: case SLOT_nvnCommandBufferBindSeparateSamplers:
    case SLOT_nvnCommandBufferClearColor: case SLOT_nvnCommandBufferClearColori:
    case SLOT_nvnCommandBufferClearColorui: case SLOT_nvnCommandBufferClearDepthStencil:
    case SLOT_nvnCommandBufferClearBuffer:
    case SLOT_nvnCommandBufferSetViewport: case SLOT_nvnCommandBufferSetViewports:
    case SLOT_nvnCommandBufferSetViewportSwizzles:
    case SLOT_nvnCommandBufferSetScissor: case SLOT_nvnCommandBufferSetScissors:
    case SLOT_nvnCommandBufferSetDepthRange: case SLOT_nvnCommandBufferSetDepthBounds:
    case SLOT_nvnCommandBufferSetDepthRanges:
    case SLOT_nvnCommandBufferSetStencilValueMask: case SLOT_nvnCommandBufferSetStencilMask:
    case SLOT_nvnCommandBufferSetStencilRef: case SLOT_nvnCommandBufferSetBlendColor:
    case SLOT_nvnCommandBufferSetPointSize: case SLOT_nvnCommandBufferSetLineWidth:
    case SLOT_nvnCommandBufferSetAlphaRef: case SLOT_nvnCommandBufferSetConservativeRasterDilate:
    case SLOT_nvnCommandBufferSetPolygonOffsetClamp: case SLOT_nvnCommandBufferSetSampleMask:
    case SLOT_nvnCommandBufferSetRasterizerDiscard: case SLOT_nvnCommandBufferSetDepthClamp:
    case SLOT_nvnCommandBufferSetConservativeRasterEnable: case SLOT_nvnCommandBufferSetPatchSize:
    case SLOT_nvnCommandBufferSetTiledCacheAction: case SLOT_nvnCommandBufferSetRenderEnable:
    case SLOT_nvnCommandBufferSetRenderEnableConditional:
    case SLOT_nvnCommandBufferDiscardColor: case SLOT_nvnCommandBufferDiscardDepthStencil:
    case SLOT_nvnCommandBufferBarrier: case SLOT_nvnCommandBufferResetCounter:
    case SLOT_nvnCommandBufferSetPrimitiveRestart: case SLOT_nvnCommandBufferSetTiledCacheTileSize:
    case SLOT_nvnCommandBufferSetSubpixelPrecisionBias:
    case SLOT_nvnCommandBufferSetInnerTessellationLevels:
    case SLOT_nvnCommandBufferSetOuterTessellationLevels:
    case SLOT_nvnCommandBufferBindCoverageModulationTable:
    case SLOT_nvnCommandBufferDrawArrays: case SLOT_nvnCommandBufferDrawArraysInstanced:
    case SLOT_nvnCommandBufferDrawElements: case SLOT_nvnCommandBufferDrawElementsBaseVertex:
    case SLOT_nvnCommandBufferDrawElementsInstanced: case SLOT_nvnCommandBufferDrawArraysIndirect:
    case SLOT_nvnCommandBufferDrawElementsIndirect: case SLOT_nvnCommandBufferDrawTexture:
    case SLOT_nvnCommandBufferDispatchCompute: case SLOT_nvnCommandBufferDispatchComputeIndirect:
    case SLOT_nvnCommandBufferCopyBufferToBuffer: case SLOT_nvnCommandBufferUpdateUniformBuffer:
    case SLOT_nvnCommandBufferSetCopyRowStride: case SLOT_nvnCommandBufferSetCopyImageStride:
    case SLOT_nvnCommandBufferGetCopyRowStride: case SLOT_nvnCommandBufferGetCopyImageStride:
    case SLOT_nvnCommandBufferPushDebugGroupStatic: case SLOT_nvnCommandBufferPushDebugGroupDynamic:
    case SLOT_nvnCommandBufferPushDebugGroup: case SLOT_nvnCommandBufferPopDebugGroup:
    case SLOT_nvnCommandBufferPopDebugGroupId: case SLOT_nvnCommandBufferInsertDebugMarkerStatic:
    case SLOT_nvnCommandBufferInsertDebugMarkerDynamic: case SLOT_nvnCommandBufferInsertDebugMarker:
    case SLOT_nvnCommandBufferInsertDebugMarkerCompute:
    case SLOT_nvnCommandBufferInsertDebugMarkerGraphics:
    case SLOT_nvnCommandBufferPopDebugGroupCompute: case SLOT_nvnCommandBufferPopDebugGroupGraphics:
    case SLOT_nvnCommandBufferPushDebugGroupCompute:
    case SLOT_nvnCommandBufferPushDebugGroupGraphics:
    case SLOT_nvnCommandBufferBeginTransformFeedback:
    case SLOT_nvnCommandBufferEndTransformFeedback:
    case SLOT_nvnCommandBufferPauseTransformFeedback:
    case SLOT_nvnCommandBufferResumeTransformFeedback:
    case SLOT_nvnCommandBufferDrawTransformFeedback:
    case SLOT_nvnCommandBufferReportCounter: case SLOT_nvnCommandBufferReportValue:
        return 1;
    default: return 0;
    }
}

int a32_slot_is_read_only_cmd(uint32_t slot) {
    if (slot < A32_NVN_FIRST || slot >= A32_NVN_FIRST + A32_NVN_LIMIT) return 0;
    unsigned id = slot - A32_NVN_FIRST;
    // Shared refers to the registry. Guest-owned state and a caller's own
    // command buffer can change. Resolution, object lifetimes, bulk texel
    // transfers, event writes and queue boundaries stay exclusive.
    switch (id) {
    case SLOT_nvnDeviceBuilderSetDefaults: case SLOT_nvnDeviceBuilderSetFlags:
    case SLOT_nvnQueueBuilderSetDefaults: case SLOT_nvnQueueBuilderSetDevice:
    case SLOT_nvnQueueBuilderSetFlags: case SLOT_nvnQueueBuilderSetCommandMemorySize:
    case SLOT_nvnQueueBuilderSetComputeMemorySize: case SLOT_nvnQueueBuilderSetControlMemorySize:
    case SLOT_nvnQueueBuilderSetCommandFlushThreshold: case SLOT_nvnQueueBuilderSetQueueMemory:
    case SLOT_nvnQueueBuilderSetQueuePriority: case SLOT_nvnQueueBuilderGetQueueMemorySize:
    case SLOT_nvnQueueBuilderGetDevice: case SLOT_nvnQueueBuilderGetFlags:
    case SLOT_nvnQueueBuilderGetCommandMemorySize: case SLOT_nvnQueueBuilderGetComputeMemorySize:
    case SLOT_nvnQueueBuilderGetControlMemorySize: case SLOT_nvnQueueBuilderGetCommandFlushThreshold:
    case SLOT_nvnQueueBuilderGetMemory: case SLOT_nvnQueueBuilderGetMemorySize:
    case SLOT_nvnQueueBuilderGetQueuePriority: case SLOT_nvnQueueSubmitCommands:
    case SLOT_nvnTextureBuilderSetDefaults: case SLOT_nvnTextureBuilderSetDevice:
    case SLOT_nvnTextureBuilderSetFlags: case SLOT_nvnTextureBuilderSetTarget:
    case SLOT_nvnTextureBuilderSetWidth: case SLOT_nvnTextureBuilderSetHeight:
    case SLOT_nvnTextureBuilderSetDepth: case SLOT_nvnTextureBuilderSetSize1D:
    case SLOT_nvnTextureBuilderSetSize2D: case SLOT_nvnTextureBuilderSetSize3D:
    case SLOT_nvnTextureBuilderSetLevels: case SLOT_nvnTextureBuilderSetFormat:
    case SLOT_nvnTextureBuilderSetSamples: case SLOT_nvnTextureBuilderSetStride:
    case SLOT_nvnTextureBuilderSetSwizzle: case SLOT_nvnTextureBuilderSetDepthStencilMode:
    case SLOT_nvnTextureBuilderSetStorage: case SLOT_nvnTextureBuilderSetPackagedTextureLayout:
    case SLOT_nvnTextureBuilderSetPackagedTextureData: case SLOT_nvnTextureBuilderSetGLTextureName:
    case SLOT_nvnTextureBuilderGetStorageSize: case SLOT_nvnTextureBuilderGetStorageAlignment:
    case SLOT_nvnTextureBuilderGetZCullStorageSize: case SLOT_nvnTextureBuilderGetSparseTileLayout:
    case SLOT_nvnTextureBuilderGetStorageClass: case SLOT_nvnTextureBuilderGetRawStorageClass:
    case SLOT_nvnTextureBuilderGetDevice: case SLOT_nvnTextureBuilderGetMemoryPool:
    case SLOT_nvnTextureBuilderGetMemoryOffset: case SLOT_nvnTextureBuilderGetPackagedTextureData:
    case SLOT_nvnTextureBuilderGetFlags: case SLOT_nvnTextureBuilderGetTarget:
    case SLOT_nvnTextureBuilderGetWidth: case SLOT_nvnTextureBuilderGetHeight:
    case SLOT_nvnTextureBuilderGetDepth: case SLOT_nvnTextureBuilderGetLevels:
    case SLOT_nvnTextureBuilderGetFormat: case SLOT_nvnTextureBuilderGetSamples:
    case SLOT_nvnTextureBuilderGetStride: case SLOT_nvnTextureBuilderGetDepthStencilMode:
    case SLOT_nvnTextureBuilderGetGLTextureName: case SLOT_nvnTextureGetFlags:
    case SLOT_nvnTextureGetTarget: case SLOT_nvnTextureGetWidth:
    case SLOT_nvnTextureGetHeight: case SLOT_nvnTextureGetDepth:
    case SLOT_nvnTextureGetLevels: case SLOT_nvnTextureGetFormat:
    case SLOT_nvnTextureGetSamples: case SLOT_nvnTextureGetStride:
    case SLOT_nvnTextureGetStorageSize: case SLOT_nvnTextureGetZCullStorageSize:
    case SLOT_nvnTextureGetDepthStencilMode: case SLOT_nvnTextureGetStorageClass:
    case SLOT_nvnTextureGetRawStorageClass: case SLOT_nvnTextureGetMemoryPool:
    case SLOT_nvnTextureGetMemoryOffset: case SLOT_nvnTextureGetTextureAddress:
    case SLOT_nvnTextureGetSparseTileLayout: case SLOT_nvnTextureGetSwizzle:
    case SLOT_nvnTextureCompare: case SLOT_nvnTextureGetViewOffset:
    case SLOT_nvnTextureFlushTexels: case SLOT_nvnTextureInvalidateTexels:
    case SLOT_nvnTextureViewSetDefaults: case SLOT_nvnTextureViewSetLevels:
    case SLOT_nvnTextureViewSetLayers: case SLOT_nvnTextureViewSetFormat:
    case SLOT_nvnTextureViewSetTarget: case SLOT_nvnTextureViewSetDepthStencilMode:
    case SLOT_nvnTextureViewSetSwizzle: case SLOT_nvnTextureViewGetLevels:
    case SLOT_nvnTextureViewGetLayers: case SLOT_nvnTextureViewGetFormat:
    case SLOT_nvnTextureViewGetTarget: case SLOT_nvnTextureViewGetDepthStencilMode:
    case SLOT_nvnTextureViewGetSwizzle: case SLOT_nvnWindowBuilderSetDefaults:
    case SLOT_nvnWindowBuilderSetDevice: case SLOT_nvnWindowBuilderSetNativeWindow:
    case SLOT_nvnWindowBuilderSetTextures: case SLOT_nvnWindowBuilderSetPresentInterval:
    case SLOT_nvnWindowBuilderSetNumActiveTextures: case SLOT_nvnWindowBuilderGetDevice:
    case SLOT_nvnWindowBuilderGetNativeWindow: case SLOT_nvnWindowBuilderGetPresentInterval:
    case SLOT_nvnWindowBuilderGetNumTextures: case SLOT_nvnWindowBuilderGetTexture:
    case SLOT_nvnWindowGetPresentInterval: case SLOT_nvnWindowGetCrop:
    case SLOT_nvnWindowGetNativeWindow: case SLOT_nvnWindowGetNumTextures:
    case SLOT_nvnBufferBuilderSetDefaults: case SLOT_nvnBufferBuilderSetDevice:
    case SLOT_nvnBufferBuilderSetStorage: case SLOT_nvnBufferBuilderGetDevice:
    case SLOT_nvnBufferBuilderGetMemoryPool: case SLOT_nvnBufferBuilderGetMemoryOffset:
    case SLOT_nvnBufferBuilderGetSize: case SLOT_nvnBufferMap:
    case SLOT_nvnBufferGetAddress: case SLOT_nvnBufferGetMemoryPool:
    case SLOT_nvnBufferGetMemoryOffset: case SLOT_nvnBufferGetSize:
    case SLOT_nvnBufferFlushMappedRange: case SLOT_nvnBufferInvalidateMappedRange:
    case SLOT_nvnBufferGetDebugID: case SLOT_nvnEventBuilderSetDefaults:
    case SLOT_nvnEventBuilderSetStorage: case SLOT_nvnEventBuilderGetStorage:
    case SLOT_nvnEventBuilderGetMemoryPool: case SLOT_nvnEventBuilderGetMemoryOffset:
    case SLOT_nvnEventGetValue: case SLOT_nvnEventGetMemoryPool:
    case SLOT_nvnEventGetMemoryOffset:
    case SLOT_nvnCommandBufferInitialize: case SLOT_nvnCommandBufferFinalize:
    case SLOT_nvnCommandBufferIsRecording:
    case SLOT_nvnCommandBufferCallCommands: case SLOT_nvnCommandBufferCopyCommands:
    case SLOT_nvnCommandBufferSetRenderTargets: case SLOT_nvnCommandBufferClearTexture:
    case SLOT_nvnCommandBufferClearTexturei: case SLOT_nvnCommandBufferClearTextureui:
    case SLOT_nvnCommandBufferResolveDepthBuffer: case SLOT_nvnCommandBufferCopyBufferToTexture:
    case SLOT_nvnCommandBufferCopyTextureToBuffer: case SLOT_nvnCommandBufferCopyTextureToTexture:
    case SLOT_nvnCommandBufferDownsample: case SLOT_nvnCommandBufferTiledDownsample:
    case SLOT_nvnCommandBufferDownsampleTextureView: case SLOT_nvnCommandBufferTiledDownsampleTextureView:
    case SLOT_nvnCommandBufferFenceSync: case SLOT_nvnCommandBufferWaitSync:
    case SLOT_nvnCommandBufferWaitEvent: case SLOT_nvnCommandBufferSignalEvent:
    case SLOT_nvnCommandBufferSaveZCullData: case SLOT_nvnCommandBufferRestoreZCullData:
    case SLOT_nvnBlendStateSetDefaults: case SLOT_nvnBlendStateSetBlendTarget:
    case SLOT_nvnBlendStateSetBlendFunc: case SLOT_nvnBlendStateSetBlendEquation:
    case SLOT_nvnBlendStateSetAdvancedMode: case SLOT_nvnBlendStateSetAdvancedOverlap:
    case SLOT_nvnBlendStateSetAdvancedPremultipliedSrc: case SLOT_nvnBlendStateSetAdvancedNormalizedDst:
    case SLOT_nvnBlendStateGetBlendTarget: case SLOT_nvnBlendStateGetBlendFunc:
    case SLOT_nvnBlendStateGetBlendEquation: case SLOT_nvnBlendStateGetAdvancedMode:
    case SLOT_nvnBlendStateGetAdvancedOverlap: case SLOT_nvnBlendStateGetAdvancedPremultipliedSrc:
    case SLOT_nvnBlendStateGetAdvancedNormalizedDst: case SLOT_nvnColorStateSetDefaults:
    case SLOT_nvnColorStateSetBlendEnable: case SLOT_nvnColorStateSetLogicOp:
    case SLOT_nvnColorStateSetAlphaTest: case SLOT_nvnColorStateGetBlendEnable:
    case SLOT_nvnColorStateGetLogicOp: case SLOT_nvnColorStateGetAlphaTest:
    case SLOT_nvnChannelMaskStateSetDefaults: case SLOT_nvnChannelMaskStateSetChannelMask:
    case SLOT_nvnChannelMaskStateGetChannelMask: case SLOT_nvnMultisampleStateSetDefaults:
    case SLOT_nvnMultisampleStateSetMultisampleEnable: case SLOT_nvnMultisampleStateSetSamples:
    case SLOT_nvnMultisampleStateSetAlphaToCoverageEnable: case SLOT_nvnMultisampleStateSetAlphaToCoverageDither:
    case SLOT_nvnMultisampleStateGetMultisampleEnable: case SLOT_nvnMultisampleStateGetSamples:
    case SLOT_nvnMultisampleStateGetAlphaToCoverageEnable: case SLOT_nvnMultisampleStateGetAlphaToCoverageDither:
    case SLOT_nvnMultisampleStateSetRasterSamples: case SLOT_nvnMultisampleStateGetRasterSamples:
    case SLOT_nvnMultisampleStateSetCoverageModulationMode: case SLOT_nvnMultisampleStateGetCoverageModulationMode:
    case SLOT_nvnMultisampleStateSetCoverageToColorEnable: case SLOT_nvnMultisampleStateGetCoverageToColorEnable:
    case SLOT_nvnMultisampleStateSetCoverageToColorOutput: case SLOT_nvnMultisampleStateGetCoverageToColorOutput:
    case SLOT_nvnMultisampleStateSetSampleLocationsEnable: case SLOT_nvnMultisampleStateGetSampleLocationsEnable:
    case SLOT_nvnMultisampleStateGetSampleLocationsGrid: case SLOT_nvnMultisampleStateSetSampleLocationsGridEnable:
    case SLOT_nvnMultisampleStateGetSampleLocationsGridEnable: case SLOT_nvnMultisampleStateSetSampleLocations:
    case SLOT_nvnPolygonStateSetDefaults: case SLOT_nvnPolygonStateSetCullFace:
    case SLOT_nvnPolygonStateSetFrontFace: case SLOT_nvnPolygonStateSetPolygonMode:
    case SLOT_nvnPolygonStateSetPolygonOffsetEnables: case SLOT_nvnPolygonStateGetCullFace:
    case SLOT_nvnPolygonStateGetFrontFace: case SLOT_nvnPolygonStateGetPolygonMode:
    case SLOT_nvnPolygonStateGetPolygonOffsetEnables: case SLOT_nvnDepthStencilStateSetDefaults:
    case SLOT_nvnDepthStencilStateSetDepthTestEnable: case SLOT_nvnDepthStencilStateSetDepthWriteEnable:
    case SLOT_nvnDepthStencilStateSetDepthFunc: case SLOT_nvnDepthStencilStateSetStencilTestEnable:
    case SLOT_nvnDepthStencilStateSetStencilFunc: case SLOT_nvnDepthStencilStateSetStencilOp:
    case SLOT_nvnDepthStencilStateGetDepthTestEnable: case SLOT_nvnDepthStencilStateGetDepthWriteEnable:
    case SLOT_nvnDepthStencilStateGetDepthFunc: case SLOT_nvnDepthStencilStateGetStencilTestEnable:
    case SLOT_nvnDepthStencilStateGetStencilFunc: case SLOT_nvnDepthStencilStateGetStencilOp:
    case SLOT_nvnVertexAttribStateSetDefaults: case SLOT_nvnVertexAttribStateSetFormat:
    case SLOT_nvnVertexAttribStateSetStreamIndex: case SLOT_nvnVertexAttribStateGetFormat:
    case SLOT_nvnVertexAttribStateGetStreamIndex: case SLOT_nvnVertexStreamStateSetDefaults:
    case SLOT_nvnVertexStreamStateSetStride: case SLOT_nvnVertexStreamStateSetDivisor:
    case SLOT_nvnVertexStreamStateGetStride: case SLOT_nvnVertexStreamStateGetDivisor:
    case SLOT_nvnDeviceGetSeparateTextureHandle: case SLOT_nvnDeviceGetSeparateSamplerHandle:
    case SLOT_nvnMemoryPoolBuilderSetDevice: case SLOT_nvnMemoryPoolBuilderSetDefaults:
    case SLOT_nvnMemoryPoolBuilderSetStorage: case SLOT_nvnMemoryPoolBuilderSetFlags:
    case SLOT_nvnMemoryPoolBuilderGetDevice: case SLOT_nvnMemoryPoolBuilderGetMemory:
    case SLOT_nvnMemoryPoolBuilderGetSize: case SLOT_nvnMemoryPoolBuilderGetFlags:
    case SLOT_nvnSamplerBuilderSetDevice: case SLOT_nvnSamplerBuilderSetDefaults:
    case SLOT_nvnSamplerBuilderSetMinMagFilter: case SLOT_nvnSamplerBuilderSetWrapMode:
    case SLOT_nvnSamplerBuilderSetCompare: case SLOT_nvnSamplerBuilderSetReductionFilter:
    case SLOT_nvnSamplerBuilderSetLodClamp: case SLOT_nvnSamplerBuilderSetLodBias:
    case SLOT_nvnSamplerBuilderSetMaxAnisotropy: case SLOT_nvnSamplerBuilderSetLodSnap:
    case SLOT_nvnSamplerBuilderSetBorderColor: case SLOT_nvnSamplerBuilderSetBorderColori:
    case SLOT_nvnSamplerBuilderSetBorderColorui: case SLOT_nvnSamplerCompare:
    case SLOT_nvnSamplerGetMinMagFilter: case SLOT_nvnSamplerGetWrapMode:
    case SLOT_nvnSamplerGetLodClamp: case SLOT_nvnSamplerGetLodBias:
    case SLOT_nvnSamplerGetCompare: case SLOT_nvnSamplerGetBorderColor:
    case SLOT_nvnSamplerGetBorderColori: case SLOT_nvnSamplerGetBorderColorui:
    case SLOT_nvnSamplerGetMaxAnisotropy: case SLOT_nvnSamplerGetReductionFilter:
    case SLOT_nvnSamplerGetDebugID: case SLOT_nvnSamplerPoolGetMemoryPool:
    case SLOT_nvnSamplerPoolGetMemoryOffset: case SLOT_nvnSamplerPoolGetSize:
    case SLOT_nvnTexturePoolGetMemoryPool: case SLOT_nvnTexturePoolGetMemoryOffset:
    case SLOT_nvnTexturePoolGetSize: case SLOT_nvnMemoryPoolGetFlags:
    case SLOT_nvnMemoryPoolGetSize: case SLOT_nvnMemoryPoolMap:
    case SLOT_nvnMemoryPoolGetBufferAddress: case SLOT_nvnMemoryPoolFlushMappedRange:
    case SLOT_nvnMemoryPoolInvalidateMappedRange: case SLOT_nvnDeviceGetTextureHandle:
    case SLOT_nvnDeviceGetTexelFetchHandle: case SLOT_nvnDeviceGetImageHandle:
    case SLOT_nvnDeviceGetInteger: case SLOT_nvnDeviceGetWindowOriginMode:
    case SLOT_nvnDeviceGetDepthMode: case SLOT_nvnDeviceGetTimestampInNanoseconds:
    case SLOT_nvnDeviceGetCurrentTimestampInNanoseconds:
        return 1;
    default: return cmd_skips_lru(id);
    }
}

// Forward a resolved ARM32 NVN procedure call to its PEANUTS host native
// entry point (A32_NVN_FIRST + id), performing parameter and struct translation.
int a32_call_nvn_wait(A32Bindings *b, uint32_t slot, uint32_t *r, uint8_t *vfp, A32WaitOp *wait) {
    unsigned id = slot - A32_NVN_FIRST;
    if (id >= SLOT_COUNT || !b->nvn[id]) return 0;
    a32_tls_last_nvn = names[id];
    void *fn = b->nvn[id];
    if (id == SLOT_nvnDeviceGetProcAddress) return resolve(b, fn, r, 0);
    if (id == SLOT_nvnSetExternalDebuggerEnabledNVX) {
        ((void (*)(NVNboolean))fn)((NVNboolean)r[0]);
        return 1;
    }
    if (id == SLOT_nvnDeviceBuilderSetDefaults || id == SLOT_nvnDeviceBuilderSetFlags) {
        NVNdeviceBuilder *builder = object(b, r[0], sizeof *builder, 4, 1);
        if (!builder) return -1;
        if (id == SLOT_nvnDeviceBuilderSetDefaults)
            ((NVNT_nvnDeviceBuilderSetDefaults)fn)(builder);
        else ((NVNT_nvnDeviceBuilderSetFlags)fn)(builder, (int32_t)r[1]);
        return 1;
    }
    switch (id) {
    case SLOT_nvnDeviceInitialize: return init_device(b, fn, r);
    case SLOT_nvnQueueBuilderSetDefaults: case SLOT_nvnQueueBuilderSetDevice:
    case SLOT_nvnQueueBuilderSetFlags: case SLOT_nvnQueueBuilderSetCommandMemorySize:
    case SLOT_nvnQueueBuilderSetComputeMemorySize: case SLOT_nvnQueueBuilderSetControlMemorySize:
    case SLOT_nvnQueueBuilderSetCommandFlushThreshold: case SLOT_nvnQueueBuilderSetQueueMemory:
    case SLOT_nvnQueueBuilderSetQueuePriority: case SLOT_nvnQueueBuilderGetQueueMemorySize:
    case SLOT_nvnQueueBuilderGetDevice: case SLOT_nvnQueueBuilderGetFlags:
    case SLOT_nvnQueueBuilderGetCommandMemorySize: case SLOT_nvnQueueBuilderGetComputeMemorySize:
    case SLOT_nvnQueueBuilderGetControlMemorySize: case SLOT_nvnQueueBuilderGetCommandFlushThreshold:
    case SLOT_nvnQueueBuilderGetMemory: case SLOT_nvnQueueBuilderGetMemorySize:
    case SLOT_nvnQueueBuilderGetQueuePriority:
        return queue_builder(b, id, fn, r);
    case SLOT_nvnQueueInitialize: return init_queue(b, fn, r);
    case SLOT_nvnQueueFinalize: case SLOT_nvnQueueSetDebugLabel:
    case SLOT_nvnQueueFlush: case SLOT_nvnQueueFinish:
    case SLOT_nvnQueueResetMemoryUsageCounts: case SLOT_nvnQueueGetError:
    case SLOT_nvnQueueFenceSync: case SLOT_nvnQueueWaitSync:
    case SLOT_nvnQueueAcquireTexture: case SLOT_nvnQueuePresentTexture:
    case SLOT_nvnQueueSubmitCommands:
        return queue_call(b, id, fn, r, wait);
    case SLOT_nvnTextureBuilderSetDefaults: case SLOT_nvnTextureBuilderSetDevice:
    case SLOT_nvnTextureBuilderSetFlags: case SLOT_nvnTextureBuilderSetTarget:
    case SLOT_nvnTextureBuilderSetWidth: case SLOT_nvnTextureBuilderSetHeight:
    case SLOT_nvnTextureBuilderSetDepth: case SLOT_nvnTextureBuilderSetSize1D:
    case SLOT_nvnTextureBuilderSetSize2D: case SLOT_nvnTextureBuilderSetSize3D:
    case SLOT_nvnTextureBuilderSetLevels: case SLOT_nvnTextureBuilderSetFormat:
    case SLOT_nvnTextureBuilderSetSamples: case SLOT_nvnTextureBuilderSetStride:
    case SLOT_nvnTextureBuilderSetSwizzle: case SLOT_nvnTextureBuilderSetDepthStencilMode:
    case SLOT_nvnTextureBuilderSetStorage: case SLOT_nvnTextureBuilderSetPackagedTextureLayout:
    case SLOT_nvnTextureBuilderSetPackagedTextureData: case SLOT_nvnTextureBuilderSetGLTextureName:
    case SLOT_nvnTextureBuilderGetStorageSize: case SLOT_nvnTextureBuilderGetStorageAlignment:
    case SLOT_nvnTextureBuilderGetZCullStorageSize: case SLOT_nvnTextureBuilderGetSparseTileLayout:
    case SLOT_nvnTextureBuilderGetStorageClass: case SLOT_nvnTextureBuilderGetRawStorageClass:
    case SLOT_nvnTextureBuilderGetDevice: case SLOT_nvnTextureBuilderGetMemoryPool:
    case SLOT_nvnTextureBuilderGetMemoryOffset: case SLOT_nvnTextureBuilderGetPackagedTextureData:
    case SLOT_nvnTextureBuilderGetFlags: case SLOT_nvnTextureBuilderGetTarget:
    case SLOT_nvnTextureBuilderGetWidth: case SLOT_nvnTextureBuilderGetHeight:
    case SLOT_nvnTextureBuilderGetDepth: case SLOT_nvnTextureBuilderGetLevels:
    case SLOT_nvnTextureBuilderGetFormat: case SLOT_nvnTextureBuilderGetSamples:
    case SLOT_nvnTextureBuilderGetStride: case SLOT_nvnTextureBuilderGetDepthStencilMode:
    case SLOT_nvnTextureBuilderGetGLTextureName:
        return texture_builder(b, id, fn, r);
    case SLOT_nvnTextureInitialize: return init_texture(b, fn, r);
    case SLOT_nvnTextureFinalize: case SLOT_nvnTextureSetDebugLabel:
    case SLOT_nvnTextureGetFlags: case SLOT_nvnTextureGetTarget:
    case SLOT_nvnTextureGetWidth: case SLOT_nvnTextureGetHeight:
    case SLOT_nvnTextureGetDepth: case SLOT_nvnTextureGetLevels:
    case SLOT_nvnTextureGetFormat: case SLOT_nvnTextureGetSamples:
    case SLOT_nvnTextureGetStride: case SLOT_nvnTextureGetStorageSize:
    case SLOT_nvnTextureGetZCullStorageSize: case SLOT_nvnTextureGetDepthStencilMode:
    case SLOT_nvnTextureGetStorageClass: case SLOT_nvnTextureGetRawStorageClass:
    case SLOT_nvnTextureGetMemoryPool: case SLOT_nvnTextureGetMemoryOffset:
    case SLOT_nvnTextureGetTextureAddress: case SLOT_nvnTextureGetSparseTileLayout:
    case SLOT_nvnTextureGetSwizzle: case SLOT_nvnTextureCompare:
    case SLOT_nvnTextureGetViewOffset: case SLOT_nvnTextureFlushTexels:
    case SLOT_nvnTextureInvalidateTexels:
    case SLOT_nvnTextureWriteTexels: case SLOT_nvnTextureWriteTexelsStrided:
    case SLOT_nvnTextureReadTexels: case SLOT_nvnTextureReadTexelsStrided:
        return texture_call(b, id, fn, r, wait);
    case SLOT_nvnTextureViewSetDefaults: case SLOT_nvnTextureViewSetLevels:
    case SLOT_nvnTextureViewSetLayers: case SLOT_nvnTextureViewSetFormat:
    case SLOT_nvnTextureViewSetTarget: case SLOT_nvnTextureViewSetDepthStencilMode:
    case SLOT_nvnTextureViewSetSwizzle: case SLOT_nvnTextureViewGetLevels:
    case SLOT_nvnTextureViewGetLayers: case SLOT_nvnTextureViewGetFormat:
    case SLOT_nvnTextureViewGetTarget: case SLOT_nvnTextureViewGetDepthStencilMode:
    case SLOT_nvnTextureViewGetSwizzle:
        return texture_view_call(b, id, fn, r);
    case SLOT_nvnTexturePoolRegisterTexture: case SLOT_nvnTexturePoolRegisterImage:
        return register_texture(b, id, fn, r);
    case SLOT_nvnWindowBuilderSetDefaults: case SLOT_nvnWindowBuilderSetDevice:
    case SLOT_nvnWindowBuilderSetNativeWindow: case SLOT_nvnWindowBuilderSetTextures:
    case SLOT_nvnWindowBuilderSetPresentInterval: case SLOT_nvnWindowBuilderSetNumActiveTextures:
    case SLOT_nvnWindowBuilderGetDevice: case SLOT_nvnWindowBuilderGetNativeWindow:
    case SLOT_nvnWindowBuilderGetPresentInterval: case SLOT_nvnWindowBuilderGetNumTextures:
    case SLOT_nvnWindowBuilderGetTexture:
        return window_builder(b, id, r);
    case SLOT_nvnWindowInitialize: return init_window(b, fn, r);
    case SLOT_nvnWindowFinalize: case SLOT_nvnWindowSetDebugLabel:
    case SLOT_nvnWindowGetPresentInterval: case SLOT_nvnWindowSetPresentInterval:
    case SLOT_nvnWindowSetCrop: case SLOT_nvnWindowGetCrop:
    case SLOT_nvnWindowGetNativeWindow: case SLOT_nvnWindowGetNumTextures:
    case SLOT_nvnWindowSetNumActiveTextures: case SLOT_nvnWindowAcquireTexture:
        return window_call(b, id, fn, r, wait);
    case SLOT_nvnSyncInitialize: return init_sync(b, fn, r);
    case SLOT_nvnSyncFinalize: case SLOT_nvnSyncSetDebugLabel: case SLOT_nvnSyncWait:
        return sync_call(b, id, fn, r, wait);
    case SLOT_nvnBufferBuilderSetDefaults: case SLOT_nvnBufferBuilderSetDevice:
    case SLOT_nvnBufferBuilderSetStorage: case SLOT_nvnBufferBuilderGetDevice:
    case SLOT_nvnBufferBuilderGetMemoryPool: case SLOT_nvnBufferBuilderGetMemoryOffset:
    case SLOT_nvnBufferBuilderGetSize:
        return buffer_builder(b, id, r);
    case SLOT_nvnBufferInitialize: return init_buffer(b, fn, r);
    case SLOT_nvnBufferFinalize: case SLOT_nvnBufferSetDebugLabel:
    case SLOT_nvnBufferMap: case SLOT_nvnBufferGetAddress:
    case SLOT_nvnBufferGetMemoryPool: case SLOT_nvnBufferGetMemoryOffset:
    case SLOT_nvnBufferGetSize: case SLOT_nvnBufferFlushMappedRange:
    case SLOT_nvnBufferInvalidateMappedRange: case SLOT_nvnBufferGetDebugID:
        return buffer_call(b, id, fn, r);
    case SLOT_nvnEventBuilderSetDefaults: case SLOT_nvnEventBuilderSetStorage:
    case SLOT_nvnEventBuilderGetStorage: case SLOT_nvnEventBuilderGetMemoryPool:
    case SLOT_nvnEventBuilderGetMemoryOffset:
        return event_builder(b, id, r);
    case SLOT_nvnEventInitialize: return init_event(b, fn, r);
    case SLOT_nvnEventFinalize: case SLOT_nvnEventGetValue:
    case SLOT_nvnEventSignal: case SLOT_nvnEventGetMemoryPool:
    case SLOT_nvnEventGetMemoryOffset:
        return event_call(b, id, fn, r);
    case SLOT_nvnCommandBufferInitialize: return init_cmd(b, fn, r, wait);
    case SLOT_nvnCommandBufferFinalize: case SLOT_nvnCommandBufferSetDebugLabel:
    case SLOT_nvnCommandBufferSetMemoryCallback: case SLOT_nvnCommandBufferSetMemoryCallbackData:
    case SLOT_nvnCommandBufferGetMemoryCallback: case SLOT_nvnCommandBufferGetMemoryCallbackData:
    case SLOT_nvnCommandBufferAddCommandMemory: case SLOT_nvnCommandBufferAddControlMemory:
    case SLOT_nvnCommandBufferGetCommandMemorySize: case SLOT_nvnCommandBufferGetCommandMemoryUsed:
    case SLOT_nvnCommandBufferGetCommandMemoryFree: case SLOT_nvnCommandBufferGetControlMemorySize:
    case SLOT_nvnCommandBufferGetControlMemoryUsed: case SLOT_nvnCommandBufferGetControlMemoryFree:
    case SLOT_nvnCommandBufferBeginRecording: case SLOT_nvnCommandBufferEndRecording:
    case SLOT_nvnCommandBufferIsRecording: case SLOT_nvnCommandBufferCallCommands:
    case SLOT_nvnCommandBufferCopyCommands:
    case SLOT_nvnCommandBufferPushDebugGroupStatic: case SLOT_nvnCommandBufferPushDebugGroupDynamic:
    case SLOT_nvnCommandBufferPushDebugGroup: case SLOT_nvnCommandBufferPopDebugGroup:
    case SLOT_nvnCommandBufferPopDebugGroupId: case SLOT_nvnCommandBufferInsertDebugMarkerStatic:
    case SLOT_nvnCommandBufferInsertDebugMarkerDynamic: case SLOT_nvnCommandBufferInsertDebugMarker:
    case SLOT_nvnCommandBufferInsertDebugMarkerCompute: case SLOT_nvnCommandBufferInsertDebugMarkerGraphics:
    case SLOT_nvnCommandBufferPopDebugGroupCompute: case SLOT_nvnCommandBufferPopDebugGroupGraphics:
    case SLOT_nvnCommandBufferPushDebugGroupCompute: case SLOT_nvnCommandBufferPushDebugGroupGraphics:
    case SLOT_nvnCommandBufferBindBlendState: case SLOT_nvnCommandBufferBindChannelMaskState:
    case SLOT_nvnCommandBufferBindColorState: case SLOT_nvnCommandBufferBindMultisampleState:
    case SLOT_nvnCommandBufferBindPolygonState: case SLOT_nvnCommandBufferBindDepthStencilState:
    case SLOT_nvnCommandBufferBindVertexAttribState: case SLOT_nvnCommandBufferBindVertexStreamState:
    case SLOT_nvnCommandBufferBindProgram: case SLOT_nvnCommandBufferSetTexturePool:
    case SLOT_nvnCommandBufferSetSamplerPool: case SLOT_nvnCommandBufferSetShaderScratchMemory:
    case SLOT_nvnCommandBufferBindVertexBuffer: case SLOT_nvnCommandBufferBindVertexBuffers:
    case SLOT_nvnCommandBufferBindUniformBuffer: case SLOT_nvnCommandBufferBindUniformBuffers:
    case SLOT_nvnCommandBufferBindStorageBuffer: case SLOT_nvnCommandBufferBindStorageBuffers:
    case SLOT_nvnCommandBufferBindTransformFeedbackBuffer:
    case SLOT_nvnCommandBufferBindTransformFeedbackBuffers:
    case SLOT_nvnCommandBufferBindTexture: case SLOT_nvnCommandBufferBindTextures:
    case SLOT_nvnCommandBufferBindImage: case SLOT_nvnCommandBufferBindImages:
    case SLOT_nvnCommandBufferBindSeparateTexture: case SLOT_nvnCommandBufferBindSeparateSampler:
    case SLOT_nvnCommandBufferBindSeparateTextures: case SLOT_nvnCommandBufferBindSeparateSamplers:
    case SLOT_nvnCommandBufferSetRenderTargets: case SLOT_nvnCommandBufferClearColor:
    case SLOT_nvnCommandBufferClearColori: case SLOT_nvnCommandBufferClearColorui:
    case SLOT_nvnCommandBufferClearDepthStencil: case SLOT_nvnCommandBufferClearTexture:
    case SLOT_nvnCommandBufferClearTexturei: case SLOT_nvnCommandBufferClearTextureui:
    case SLOT_nvnCommandBufferClearBuffer: case SLOT_nvnCommandBufferSetViewport:
    case SLOT_nvnCommandBufferSetViewports: case SLOT_nvnCommandBufferSetViewportSwizzles:
    case SLOT_nvnCommandBufferSetScissor: case SLOT_nvnCommandBufferSetScissors:
    case SLOT_nvnCommandBufferSetDepthRange: case SLOT_nvnCommandBufferSetDepthBounds:
    case SLOT_nvnCommandBufferSetDepthRanges: case SLOT_nvnCommandBufferSetStencilValueMask:
    case SLOT_nvnCommandBufferSetStencilMask: case SLOT_nvnCommandBufferSetStencilRef:
    case SLOT_nvnCommandBufferSetBlendColor: case SLOT_nvnCommandBufferSetPointSize:
    case SLOT_nvnCommandBufferSetLineWidth: case SLOT_nvnCommandBufferSetAlphaRef:
    case SLOT_nvnCommandBufferSetConservativeRasterDilate:
    case SLOT_nvnCommandBufferSetPolygonOffsetClamp: case SLOT_nvnCommandBufferSetSampleMask:
    case SLOT_nvnCommandBufferSetRasterizerDiscard: case SLOT_nvnCommandBufferSetDepthClamp:
    case SLOT_nvnCommandBufferSetConservativeRasterEnable: case SLOT_nvnCommandBufferSetPatchSize:
    case SLOT_nvnCommandBufferSetTiledCacheAction: case SLOT_nvnCommandBufferSetRenderEnable:
    case SLOT_nvnCommandBufferDiscardColor: case SLOT_nvnCommandBufferBarrier:
    case SLOT_nvnCommandBufferResetCounter: case SLOT_nvnCommandBufferSetPrimitiveRestart:
    case SLOT_nvnCommandBufferSetTiledCacheTileSize:
    case SLOT_nvnCommandBufferSetSubpixelPrecisionBias:
    case SLOT_nvnCommandBufferDiscardDepthStencil: case SLOT_nvnCommandBufferResolveDepthBuffer:
    case SLOT_nvnCommandBufferSetInnerTessellationLevels:
    case SLOT_nvnCommandBufferSetOuterTessellationLevels:
    case SLOT_nvnCommandBufferBindCoverageModulationTable:
    case SLOT_nvnCommandBufferDrawArrays: case SLOT_nvnCommandBufferDrawArraysInstanced:
    case SLOT_nvnCommandBufferDrawElements: case SLOT_nvnCommandBufferDrawElementsBaseVertex:
    case SLOT_nvnCommandBufferDrawElementsInstanced:
    case SLOT_nvnCommandBufferDrawArraysIndirect: case SLOT_nvnCommandBufferDrawElementsIndirect:
    case SLOT_nvnCommandBufferDrawTexture: case SLOT_nvnCommandBufferDispatchCompute:
    case SLOT_nvnCommandBufferDispatchComputeIndirect:
    case SLOT_nvnCommandBufferCopyBufferToTexture: case SLOT_nvnCommandBufferCopyTextureToBuffer:
    case SLOT_nvnCommandBufferCopyTextureToTexture: case SLOT_nvnCommandBufferCopyBufferToBuffer:
    case SLOT_nvnCommandBufferUpdateUniformBuffer: case SLOT_nvnCommandBufferDownsample:
    case SLOT_nvnCommandBufferTiledDownsample: case SLOT_nvnCommandBufferDownsampleTextureView:
    case SLOT_nvnCommandBufferTiledDownsampleTextureView: case SLOT_nvnCommandBufferFenceSync:
    case SLOT_nvnCommandBufferWaitSync: case SLOT_nvnCommandBufferWaitEvent:
    case SLOT_nvnCommandBufferSignalEvent: case SLOT_nvnCommandBufferReportCounter:
    case SLOT_nvnCommandBufferReportValue: case SLOT_nvnCommandBufferSetRenderEnableConditional:
    case SLOT_nvnCommandBufferSetCopyRowStride: case SLOT_nvnCommandBufferSetCopyImageStride:
    case SLOT_nvnCommandBufferGetCopyRowStride: case SLOT_nvnCommandBufferGetCopyImageStride:
    case SLOT_nvnCommandBufferSaveZCullData: case SLOT_nvnCommandBufferRestoreZCullData:
    case SLOT_nvnCommandBufferBeginTransformFeedback:
    case SLOT_nvnCommandBufferEndTransformFeedback:
    case SLOT_nvnCommandBufferPauseTransformFeedback:
    case SLOT_nvnCommandBufferResumeTransformFeedback:
    case SLOT_nvnCommandBufferDrawTransformFeedback:
        return cmd_call(b, id, fn, r, vfp, wait);
    case SLOT_nvnProgramInitialize: return init_program(b, fn, r);
    case SLOT_nvnProgramFinalize: case SLOT_nvnProgramSetDebugLabel:
    case SLOT_nvnProgramSetShaders: case SLOT_nvnProgramSetShadersExt:
    case SLOT_nvnProgramSetSampleShading: case SLOT_nvnProgramSetSubroutineLinkage:
        return program_call(b, id, fn, r);
    case SLOT_nvnBlendStateSetDefaults: case SLOT_nvnBlendStateSetBlendTarget:
    case SLOT_nvnBlendStateSetBlendFunc: case SLOT_nvnBlendStateSetBlendEquation:
    case SLOT_nvnBlendStateSetAdvancedMode: case SLOT_nvnBlendStateSetAdvancedOverlap:
    case SLOT_nvnBlendStateSetAdvancedPremultipliedSrc:
    case SLOT_nvnBlendStateSetAdvancedNormalizedDst: case SLOT_nvnBlendStateGetBlendTarget:
    case SLOT_nvnBlendStateGetBlendFunc: case SLOT_nvnBlendStateGetBlendEquation:
    case SLOT_nvnBlendStateGetAdvancedMode: case SLOT_nvnBlendStateGetAdvancedOverlap:
    case SLOT_nvnBlendStateGetAdvancedPremultipliedSrc:
    case SLOT_nvnBlendStateGetAdvancedNormalizedDst:
        return blend_state_call(b, id, fn, r);
    case SLOT_nvnColorStateSetDefaults: case SLOT_nvnColorStateSetBlendEnable:
    case SLOT_nvnColorStateSetLogicOp: case SLOT_nvnColorStateSetAlphaTest:
    case SLOT_nvnColorStateGetBlendEnable: case SLOT_nvnColorStateGetLogicOp:
    case SLOT_nvnColorStateGetAlphaTest:
        return color_state_call(b, id, fn, r);
    case SLOT_nvnChannelMaskStateSetDefaults: case SLOT_nvnChannelMaskStateSetChannelMask:
    case SLOT_nvnChannelMaskStateGetChannelMask:
        return channel_mask_state_call(b, id, fn, r);
    case SLOT_nvnMultisampleStateSetDefaults: case SLOT_nvnMultisampleStateSetMultisampleEnable:
    case SLOT_nvnMultisampleStateSetSamples: case SLOT_nvnMultisampleStateSetAlphaToCoverageEnable:
    case SLOT_nvnMultisampleStateSetAlphaToCoverageDither:
    case SLOT_nvnMultisampleStateGetMultisampleEnable: case SLOT_nvnMultisampleStateGetSamples:
    case SLOT_nvnMultisampleStateGetAlphaToCoverageEnable:
    case SLOT_nvnMultisampleStateGetAlphaToCoverageDither:
    case SLOT_nvnMultisampleStateSetRasterSamples: case SLOT_nvnMultisampleStateGetRasterSamples:
    case SLOT_nvnMultisampleStateSetCoverageModulationMode:
    case SLOT_nvnMultisampleStateGetCoverageModulationMode:
    case SLOT_nvnMultisampleStateSetCoverageToColorEnable:
    case SLOT_nvnMultisampleStateGetCoverageToColorEnable:
    case SLOT_nvnMultisampleStateSetCoverageToColorOutput:
    case SLOT_nvnMultisampleStateGetCoverageToColorOutput:
    case SLOT_nvnMultisampleStateSetSampleLocationsEnable:
    case SLOT_nvnMultisampleStateGetSampleLocationsEnable:
    case SLOT_nvnMultisampleStateGetSampleLocationsGrid:
    case SLOT_nvnMultisampleStateSetSampleLocationsGridEnable:
    case SLOT_nvnMultisampleStateGetSampleLocationsGridEnable:
    case SLOT_nvnMultisampleStateSetSampleLocations:
        return multisample_state_call(b, id, fn, r);
    case SLOT_nvnPolygonStateSetDefaults: case SLOT_nvnPolygonStateSetCullFace:
    case SLOT_nvnPolygonStateSetFrontFace: case SLOT_nvnPolygonStateSetPolygonMode:
    case SLOT_nvnPolygonStateSetPolygonOffsetEnables: case SLOT_nvnPolygonStateGetCullFace:
    case SLOT_nvnPolygonStateGetFrontFace: case SLOT_nvnPolygonStateGetPolygonMode:
    case SLOT_nvnPolygonStateGetPolygonOffsetEnables:
        return polygon_state_call(b, id, fn, r);
    case SLOT_nvnDepthStencilStateSetDefaults: case SLOT_nvnDepthStencilStateSetDepthTestEnable:
    case SLOT_nvnDepthStencilStateSetDepthWriteEnable: case SLOT_nvnDepthStencilStateSetDepthFunc:
    case SLOT_nvnDepthStencilStateSetStencilTestEnable: case SLOT_nvnDepthStencilStateSetStencilFunc:
    case SLOT_nvnDepthStencilStateSetStencilOp: case SLOT_nvnDepthStencilStateGetDepthTestEnable:
    case SLOT_nvnDepthStencilStateGetDepthWriteEnable: case SLOT_nvnDepthStencilStateGetDepthFunc:
    case SLOT_nvnDepthStencilStateGetStencilTestEnable: case SLOT_nvnDepthStencilStateGetStencilFunc:
    case SLOT_nvnDepthStencilStateGetStencilOp:
        return depth_stencil_state_call(b, id, fn, r);
    case SLOT_nvnVertexAttribStateSetDefaults: case SLOT_nvnVertexAttribStateSetFormat:
    case SLOT_nvnVertexAttribStateSetStreamIndex: case SLOT_nvnVertexAttribStateGetFormat:
    case SLOT_nvnVertexAttribStateGetStreamIndex:
        return vertex_attrib_state_call(b, id, fn, r);
    case SLOT_nvnVertexStreamStateSetDefaults: case SLOT_nvnVertexStreamStateSetStride:
    case SLOT_nvnVertexStreamStateSetDivisor: case SLOT_nvnVertexStreamStateGetStride:
    case SLOT_nvnVertexStreamStateGetDivisor:
        return vertex_stream_state_call(b, id, fn, r);
    case SLOT_nvnDeviceGetSeparateTextureHandle:
    case SLOT_nvnDeviceGetSeparateSamplerHandle: {
        // AAPCS32 returns 8-byte composite NVNseparate*Handle via hidden sret pointer in r0.
        void *sret = object(b, r[0], 8, 4, 1);
        A32Device *dev = find_device(b, r[1]);
        if (!sret || !dev) return -1;
        uint64_t val = id == SLOT_nvnDeviceGetSeparateTextureHandle
            ? ((NVNT_nvnDeviceGetSeparateTextureHandle)fn)(&dev->native, (int32_t)r[2]).value
            : ((NVNT_nvnDeviceGetSeparateSamplerHandle)fn)(&dev->native, (int32_t)r[2]).value;
        memcpy(sret, &val, sizeof val);
        return 1;
    }
    case SLOT_nvnMemoryPoolBuilderSetDevice: case SLOT_nvnMemoryPoolBuilderSetDefaults:
    case SLOT_nvnMemoryPoolBuilderSetStorage: case SLOT_nvnMemoryPoolBuilderSetFlags:
    case SLOT_nvnMemoryPoolBuilderGetDevice: case SLOT_nvnMemoryPoolBuilderGetMemory:
    case SLOT_nvnMemoryPoolBuilderGetSize: case SLOT_nvnMemoryPoolBuilderGetFlags:
        return pool_builder(b, id, r);
    case SLOT_nvnMemoryPoolInitialize: return init_pool(b, r);
    case SLOT_nvnSamplerBuilderSetDevice: case SLOT_nvnSamplerBuilderSetDefaults:
    case SLOT_nvnSamplerBuilderSetMinMagFilter: case SLOT_nvnSamplerBuilderSetWrapMode:
    case SLOT_nvnSamplerBuilderSetCompare: case SLOT_nvnSamplerBuilderSetReductionFilter:
    case SLOT_nvnSamplerBuilderSetLodClamp: case SLOT_nvnSamplerBuilderSetLodBias:
    case SLOT_nvnSamplerBuilderSetMaxAnisotropy: case SLOT_nvnSamplerBuilderSetLodSnap:
    case SLOT_nvnSamplerBuilderSetBorderColor: case SLOT_nvnSamplerBuilderSetBorderColori:
    case SLOT_nvnSamplerBuilderSetBorderColorui:
        return set_sampler(b, id, fn, r, vfp);
    case SLOT_nvnSamplerInitialize: case SLOT_nvnSamplerFinalize:
    case SLOT_nvnSamplerSetDebugLabel: case SLOT_nvnSamplerCompare:
    case SLOT_nvnSamplerGetMinMagFilter: case SLOT_nvnSamplerGetWrapMode:
    case SLOT_nvnSamplerGetLodClamp: case SLOT_nvnSamplerGetLodBias:
    case SLOT_nvnSamplerGetCompare: case SLOT_nvnSamplerGetBorderColor:
    case SLOT_nvnSamplerGetBorderColori: case SLOT_nvnSamplerGetBorderColorui:
    case SLOT_nvnSamplerGetMaxAnisotropy: case SLOT_nvnSamplerGetReductionFilter:
    case SLOT_nvnSamplerGetDebugID:
        return sampler_call(b, id, fn, r, vfp);
    case SLOT_nvnSamplerPoolRegisterSampler: case SLOT_nvnSamplerPoolRegisterSamplerBuilder:
        return register_sampler(b, id, fn, r);
    case SLOT_nvnSamplerPoolInitialize: case SLOT_nvnTexturePoolInitialize:
        return init_descriptor(b, id, fn, r);
    case SLOT_nvnSamplerPoolFinalize: case SLOT_nvnSamplerPoolSetDebugLabel:
    case SLOT_nvnSamplerPoolGetMemoryPool: case SLOT_nvnSamplerPoolGetMemoryOffset:
    case SLOT_nvnSamplerPoolGetSize: return descriptor_call(b, id, fn, r, 1);
    case SLOT_nvnTexturePoolFinalize: case SLOT_nvnTexturePoolSetDebugLabel:
    case SLOT_nvnTexturePoolGetMemoryPool: case SLOT_nvnTexturePoolGetMemoryOffset:
    case SLOT_nvnTexturePoolGetSize: return descriptor_call(b, id, fn, r, 0);
    case SLOT_nvnMemoryPoolFinalize: case SLOT_nvnMemoryPoolSetDebugLabel:
    case SLOT_nvnMemoryPoolGetFlags: case SLOT_nvnMemoryPoolGetSize: case SLOT_nvnMemoryPoolMap:
    case SLOT_nvnMemoryPoolGetBufferAddress: case SLOT_nvnMemoryPoolFlushMappedRange:
    case SLOT_nvnMemoryPoolInvalidateMappedRange: case SLOT_nvnMemoryPoolMapVirtual:
        return pool_call(b, id, fn, r);
    case SLOT_nvnDeviceFinalize:
    case SLOT_nvnDeviceSetDebugLabel: case SLOT_nvnDeviceInstallDebugCallback:
    case SLOT_nvnDeviceGetTextureHandle: case SLOT_nvnDeviceGetTexelFetchHandle:
    case SLOT_nvnDeviceGetImageHandle:
    case SLOT_nvnDeviceRegisterFastClearColor: case SLOT_nvnDeviceRegisterFastClearColori:
    case SLOT_nvnDeviceRegisterFastClearColorui: case SLOT_nvnDeviceRegisterFastClearDepth:
    case SLOT_nvnDeviceGetInteger: case SLOT_nvnDeviceSetWindowOriginMode:
    case SLOT_nvnDeviceSetDepthMode: case SLOT_nvnDeviceGetWindowOriginMode:
    case SLOT_nvnDeviceGetDepthMode: case SLOT_nvnDeviceSetIntermediateShaderCache:
    case SLOT_nvnDeviceGetTimestampInNanoseconds:
    case SLOT_nvnDeviceGetCurrentTimestampInNanoseconds:
        break;
    default:
        fprintf(stderr, "[a32] unsupported NVN call %s\n", names[id]);
        return -2;
    }
    int query = id == SLOT_nvnDeviceGetInteger;
    A32Device **link = &b->devices;
    while (*link && (*link)->addr != r[0]) link = &(*link)->next;
    A32Device *dev = r[0] ? *link : NULL;
    if (!dev && (!query || r[0])) return -1;
    NVNdevice *d = dev ? &dev->native : NULL;
    switch (id) {
    case SLOT_nvnDeviceGetInteger: {
        int *out = object(b, r[2], sizeof *out, 4, 1);
        if (!out) return -1;
        ((NVNT_nvnDeviceGetInteger)fn)(d, (NVNdeviceInfo)r[1], out);
        if (r[1] <= 1) fprintf(stderr, "[a32] NVN API item %u = %d\n", r[1], *out);
        break;
    }
    case SLOT_nvnDeviceFinalize:
        if (dev->children) return -1;
        release_device(b, link);
        break;
    case SLOT_nvnDeviceSetDebugLabel:
        ((NVNT_nvnDeviceSetDebugLabel)fn)(d, NULL); break;
    case SLOT_nvnDeviceInstallDebugCallback:
        break;
    case SLOT_nvnDeviceGetTextureHandle: {
        NVNtextureHandle h = ((NVNT_nvnDeviceGetTextureHandle)fn)(d, (int32_t)r[1], (int32_t)r[2]);
        r[0] = (uint32_t)h; r[1] = (uint32_t)(h >> 32);
        break;
    }
    case SLOT_nvnDeviceGetTexelFetchHandle: {
        NVNtextureHandle h = ((NVNT_nvnDeviceGetTexelFetchHandle)fn)(d, (int32_t)r[1]);
        r[0] = (uint32_t)h; r[1] = (uint32_t)(h >> 32);
        break;
    }
    case SLOT_nvnDeviceGetImageHandle: {
        NVNimageHandle h = ((NVNT_nvnDeviceGetImageHandle)fn)(d, (int32_t)r[1]);
        r[0] = (uint32_t)h; r[1] = (uint32_t)(h >> 32);
        break;
    }
    case SLOT_nvnDeviceRegisterFastClearColor:
    case SLOT_nvnDeviceRegisterFastClearColori:
    case SLOT_nvnDeviceRegisterFastClearColorui: {
        const void *color = object(b, r[1], 16, 4, 0);
        if (!color) return -1;
        r[0] = id == SLOT_nvnDeviceRegisterFastClearColor
             ? ((NVNT_nvnDeviceRegisterFastClearColor)fn)(d, (const float *)color, (NVNformat)r[2])
             : id == SLOT_nvnDeviceRegisterFastClearColori
             ? ((NVNT_nvnDeviceRegisterFastClearColori)fn)(d, (const int *)color, (NVNformat)r[2])
             : ((NVNT_nvnDeviceRegisterFastClearColorui)fn)(d, (const uint32_t *)color, (NVNformat)r[2]);
        break;
    }
    case SLOT_nvnDeviceRegisterFastClearDepth: {
        if (!vfp) return -1;
        float depth = 0.0f;
        memcpy(&depth, vfp, sizeof depth);
        r[0] = ((NVNT_nvnDeviceRegisterFastClearDepth)fn)(d, depth);
        break;
    }
    case SLOT_nvnDeviceSetWindowOriginMode:
        ((NVNT_nvnDeviceSetWindowOriginMode)fn)(d, (NVNwindowOriginMode)r[1]); break;
    case SLOT_nvnDeviceSetDepthMode:
        ((NVNT_nvnDeviceSetDepthMode)fn)(d, (NVNdepthMode)r[1]); break;
    case SLOT_nvnDeviceGetWindowOriginMode: r[0] = ((NVNT_nvnDeviceGetWindowOriginMode)fn)(d); break;
    case SLOT_nvnDeviceGetDepthMode: r[0] = ((NVNT_nvnDeviceGetDepthMode)fn)(d); break;
    case SLOT_nvnDeviceSetIntermediateShaderCache:
        ((NVNT_nvnDeviceSetIntermediateShaderCache)fn)(d, (int32_t)r[1]); break;
    case SLOT_nvnDeviceGetTimestampInNanoseconds: {
        const void *src = object(b, r[1], sizeof(NVNcounterData), 4, 0);
        if (!src) return -1;
        _Alignas(8) NVNcounterData cd;
        memcpy(&cd, src, sizeof cd);
        uint64_t ns = ((NVNT_nvnDeviceGetTimestampInNanoseconds)fn)(d, &cd);
        r[0] = (uint32_t)ns;
        r[1] = (uint32_t)(ns >> 32);
        break;
    }
    case SLOT_nvnDeviceGetCurrentTimestampInNanoseconds: {
        uint64_t ns = ((NVNT_nvnDeviceGetCurrentTimestampInNanoseconds)fn)(d);
        r[0] = (uint32_t)ns;
        r[1] = (uint32_t)(ns >> 32);
        break;
    }
    }
    return 1;
}
