// Focused host test. No game package, renderer, device or driver required.
#include "../runtime.c"
#include "../../../gfx/nvn/nvn_protos.h"
#include <assert.h>

enum { HEAP = ARM32_HEAP_START, DEVICE = HEAP + 16384, BUILDER = HEAP + 256,
       COPY = HEAP + 512, POOL = HEAP + 1024, STORAGE = HEAP + 65536, SIZE = 32768 };
static unsigned created, finalized, ranges;
static int fail_init, bad_map;
static NVNmemoryPool *live;
static void *storage_ptr;
uint64_t a32_entropy64(void) { return 1; }
uint64_t a32_system_tick(void) { return 1; }
void *a32_find_host(const char *name) { (void)name; return NULL; }

static void defaults(NVNmemoryPoolBuilder *b) { b->reserved[0] = 1; }
static void device(NVNmemoryPoolBuilder *b, NVNdevice *dev) {
    assert(b->reserved[0] == 1 && (void *)dev == active->host->window + DEVICE);
    b->reserved[0] = 2;
}
static void storage(NVNmemoryPoolBuilder *b, void *mem, size_t bytes) {
    assert(b->reserved[0] == 2 && bytes == SIZE && mem == active->host->window + STORAGE);
    storage_ptr = mem;
    b->reserved[0] = 3;
}
static void flags(NVNmemoryPoolBuilder *b, int f) {
    assert(b->reserved[0] == 3 && f == 0x24);
    b->reserved[0] = 4;
}
static NVNboolean initialize(NVNmemoryPool *p, const NVNmemoryPoolBuilder *b) {
    assert(b->reserved[0] == 4 && (void *)p != active->host->window + POOL && !live);
    if (fail_init) return 0;
    memset(p, 0x55, sizeof *p);
    live = p;
    ++created;
    return 1;
}
static void finish(NVNmemoryPool *p) {
    assert(live == p && p->reserved[0] == 0x55);
    live = NULL;
    ++finalized;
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
static void *resolve_test(const char *name) {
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
    METHOD(GetBufferAddress, address);
    METHOD(GetSize, size_of_pool);
    METHOD(GetFlags, get_flags);
    METHOD(FlushMappedRange, flush);
    METHOD(InvalidateMappedRange, flush);
#undef METHOD
    return (void *)abort; // Guest-only builder getters must never call a host getter.
}
static uint32_t invoke4(const char *name, uint32_t a, uint32_t b, uint32_t c, uint32_t d, int expected) {
    NxArm32 *h = active->host;
    strcpy((char *)h->window + HEAP, name);
    uint32_t regs[] = {HEAP, 0, 0, 0};
    assert(a32_boot_nvn(&h->bindings, (void *)resolve_test, regs) == 1 && regs[0]);
    uint32_t slot = (regs[0] - ARM32_HLE_BASE)/4;
    regs[0] = a; regs[1] = b; regs[2] = c; regs[3] = d;
    assert(a32_call_forced(&h->bindings, slot, regs) == expected);
    if (!strcmp(name, "nvnMemoryPoolGetBufferAddress")) assert(!regs[1]);
    return regs[0];
}
static uint32_t invoke(const char *name, uint32_t a, uint32_t b, uint32_t c, int expected) {
    return invoke4(name, a, b, c, 0, expected);
}
#define CALL(name, a, b, c) invoke("nvnMemoryPool" #name, a, b, c, 1)
#define BAD(name, a, b, c) invoke("nvnMemoryPool" #name, a, b, c, -1)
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
    active = NULL;
    nxhost_arm32_close(h);
    assert(!sampler && !texture && !live && finalized == 2);
#undef DESC
    puts("PASS descriptor bounds, widths, failed init, getters, parent retention, reuse and ordered shutdown");
}

int main(int argc, char **argv) {
    NxArm32 *h = calloc(1, sizeof *h);
    assert(h && init_sync(h));
    h->sync_ready = 1;
    h->window = mmap(NULL, WINDOW, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
    assert(h->window != MAP_FAILED);
    h->memory.window = h->window;
    h->memory.host_page = (uint32_t)sysconf(_SC_PAGESIZE);
    h->memory.pool = 2u << 20;
    active = &h->main_thread;
    active->host = h;
    h->bindings.map = map_graphics;
    assert(!memory_service(h, 1, (uint32_t[]){0,2u<<20,0,0}));
    BAD(BuilderSetDefaults, BUILDER+1, 0, 0);
    CALL(BuilderSetDefaults, BUILDER, 0, 0);
    CALL(BuilderSetDevice, BUILDER, DEVICE, 0);
    CALL(BuilderSetStorage, BUILDER, STORAGE, SIZE);
    CALL(BuilderSetFlags, BUILDER, 0x24, 0);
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
    invoke("nvnMemoryPoolInitialize", POOL, BUILDER, 0, -2);
    fail_init = 1;
    assert(!CALL(Initialize, POOL, COPY, 0) && !h->bindings.pools);
    fail_init = 0;
    assert(CALL(Initialize, POOL, COPY, 0) && !rd(h->window+POOL));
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
    active = NULL;
    nxhost_arm32_close(h);
    assert(created == 2 && finalized == 2 && !live);
    puts("PASS copied builders, pool lifetime, pointer translation, range and mapping guards, cleanup");
}
