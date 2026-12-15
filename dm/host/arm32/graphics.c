// ARM32 NVN discovery follows nxnative's custom_nvnBootstrapLoader and
// custom_nvnDeviceGetProcAddress (LICENSE-nxnative). PN resolves each name.
// The guest sees a trampoline, never a truncated native function pointer.
#include "bridges.h"
#define DM_ARM32_IMPL
#include "arm32.h"
#include "../../gfx/nvn/nvn_protos.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    if (id == SLOT_COUNT) { r[0] = 0; return 1; }
    if (!b->nvn[id]) {
        void *target;
        if (bootstrap) {
            target = ((void *(*)(const char *))fn)(names[id]);
        } else {
            NVNdevice *d = object(b, r[0], sizeof(NVNdevice), 8, 0);
            if (r[0] && !d) return -1;
            target = (void *)((NVNT_nvnDeviceGetProcAddress)fn)(d, names[id]);
        }
        if (!target) { r[0] = 0; return 1; }
        b->nvn[id] = target;
        if (bootstrap || id == SLOT_nvnDeviceGetInteger)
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
    struct A32Pool *next;
    uint32_t addr, storage, bytes;
    unsigned children;
    NVNT_nvnMemoryPoolFinalize finish;
    _Alignas(16) NVNmemoryPool native;
} A32Pool;

int a32_pool_overlaps(const A32Bindings *b, uint32_t addr, uint32_t bytes) {
    for (const A32Pool *p = b->pools; p; p = p->next)
        if (overlaps(p->storage, p->bytes, addr, bytes)) return 1;
    return 0;
}

static void release_pool(A32Bindings *b, A32Pool **link) {
    A32Pool *p = *link;
    *link = p->next;
    --b->pool_count;
    p->finish(&p->native);
    free(p);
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

static void release_descriptor(A32Bindings *b, A32Descriptor **link) {
    A32Descriptor *d = *link;
    *link = d->next;
    if (d->sampler) d->finish.sampler(&d->native.sampler);
    else d->finish.texture(&d->native.texture);
    --d->parent->children;
    --b->descriptor_count;
    free(d);
}

static int init_descriptor(A32Bindings *b, unsigned id, void *fn, uint32_t *r) {
    int sampler = id == SLOT_nvnSamplerPoolInitialize;
    uint32_t addr = r[0], offset = r[2], count = r[3];
    uint32_t size = sampler ? sizeof(NVNsamplerPool) : sizeof(NVNtexturePool);
    if (!object(b, addr, size, 4, 1) || (int32_t)offset < 0 || (int32_t)count <= 0) return -1;
    A32Pool *parent = NULL;
    for (A32Pool *p = b->pools; p; p = p->next) {
        if (overlaps(p->addr, sizeof p->native, addr, size)) return -1;
        if (p->addr == r[1]) parent = p;
    }
    if (!parent || offset > parent->bytes) return -1;
    for (A32Descriptor *d = b->descriptors; d; d = d->next)
        if (overlaps(d->addr, d->sampler ? sizeof(NVNsamplerPool) : sizeof(NVNtexturePool),
                     addr, size)) return -1;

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
    while (b->descriptors) release_descriptor(b, &b->descriptors);
    while (b->pools) release_pool(b, &b->pools);
}

static int init_pool(A32Bindings *b, uint32_t *r) {
    PoolSpec s;
    const void *src = object(b, r[1], sizeof s, 4, 0);
    if (!src || !object(b, r[0], sizeof(NVNmemoryPool), 4, 1)) return -1;
    memcpy(&s, src, sizeof s);
    if (s.flags & NVN_MEMORY_POOL_FLAGS_VIRTUAL) {
        fprintf(stderr, "[a32] unsupported virtual NVN pool\n");
        return -2;
    }
    // Only persistent heap memory can back PN's retained pointer.
    if (!s.bytes || s.storage < ARM32_HEAP_START ||
        (uint64_t)s.storage + s.bytes > ARM32_HEAP_START + (uint64_t)ARM32_HEAP_SIZE) return -1;
    void *mem = object(b, s.storage, s.bytes, 1, 1);
    NVNdevice *device = object(b, s.device, sizeof *device, 8, 0);
    if (!mem || (s.device && !device)) return -1;
    for (A32Pool *p = b->pools; p; p = p->next)
        if (overlaps(p->addr, sizeof p->native, r[0], sizeof(NVNmemoryPool))) return -1;
    for (A32Descriptor *d = b->descriptors; d; d = d->next)
        if (overlaps(d->addr, d->sampler ? sizeof(NVNsamplerPool) : sizeof(NVNtexturePool),
                     r[0], sizeof(NVNmemoryPool))) return -1;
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
    set_device(&builder, device);
    storage(&builder, mem, s.bytes);
    flags(&builder, (int32_t)s.flags);
    A32Pool *p = calloc(1, sizeof *p);
    if (!p) { r[0] = 0; return 1; }
    p->addr = r[0];
    p->storage = s.storage;
    p->bytes = s.bytes;
    p->finish = finish;
    if (b->pool_logs < 4)
        fprintf(stderr, "[a32] nvnMemoryPoolInitialize bytes %u flags %#x\n", s.bytes, s.flags);
    r[0] = ((NVNT_nvnMemoryPoolInitialize)b->nvn[SLOT_nvnMemoryPoolInitialize])(&p->native, &builder);
    if (b->pool_logs++ < 4 || !r[0])
        fprintf(stderr, "[a32] nvnMemoryPoolInitialize returned %u\n", r[0]);
    if (!r[0]) { free(p); return 1; }
    p->next = b->pools;
    b->pools = p;
    ++b->pool_count;
    return 1;
}

static int pool_call(A32Bindings *b, unsigned id, void *fn, uint32_t *r) {
    A32Pool **link = &b->pools;
    while (*link && (*link)->addr != r[0]) link = &(*link)->next;
    A32Pool *p = *link;
    if (!p) return -1;
    NVNmemoryPool *pool = &p->native;
    switch (id) {
    case SLOT_nvnMemoryPoolFinalize:
        if (p->children) return -1;
        release_pool(b, link);
        break;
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
        // PN represents buffer addresses with host pointers. Use guest
        // addresses for the guest's arithmetic. GPU consumers will need
        // to translate these back before forwarding a draw.
        uint64_t addr = gpu ? ((NVNT_nvnMemoryPoolGetBufferAddress)fn)(pool)
                            : (uintptr_t)((NVNT_nvnMemoryPoolMap)fn)(pool);
        if (addr && addr != (uintptr_t)object(b, p->storage, p->bytes, 1, 1)) return -1;
        r[0] = addr ? p->storage : 0;
        if (gpu) r[1] = 0; // AAPCS32 uint64_t return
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

// PN's device and builder operations below touch scalar state only.
// Restrict the callable subset until pointer-rich layouts and callbacks
// have adapters. Looking up a procedure alone never executes it.
int a32_call_nvn(A32Bindings *b, uint32_t slot, uint32_t *r) {
    unsigned id = slot - A32_NVN_FIRST;
    if (id >= SLOT_COUNT || !b->nvn[id]) return 0;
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
    case SLOT_nvnMemoryPoolBuilderSetDevice: case SLOT_nvnMemoryPoolBuilderSetDefaults:
    case SLOT_nvnMemoryPoolBuilderSetStorage: case SLOT_nvnMemoryPoolBuilderSetFlags:
    case SLOT_nvnMemoryPoolBuilderGetDevice: case SLOT_nvnMemoryPoolBuilderGetMemory:
    case SLOT_nvnMemoryPoolBuilderGetSize: case SLOT_nvnMemoryPoolBuilderGetFlags:
        return pool_builder(b, id, r);
    case SLOT_nvnMemoryPoolInitialize: return init_pool(b, r);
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
    case SLOT_nvnMemoryPoolInvalidateMappedRange:
        return pool_call(b, id, fn, r);
    case SLOT_nvnDeviceInitialize: case SLOT_nvnDeviceFinalize:
    case SLOT_nvnDeviceGetInteger: case SLOT_nvnDeviceSetWindowOriginMode:
    case SLOT_nvnDeviceSetDepthMode: case SLOT_nvnDeviceGetWindowOriginMode:
    case SLOT_nvnDeviceGetDepthMode: case SLOT_nvnDeviceSetIntermediateShaderCache:
        break;
    default:
        fprintf(stderr, "[a32] unsupported NVN call %s\n", names[id]);
        return -2;
    }
    int query = id == SLOT_nvnDeviceGetInteger;
    int write = !query && id != SLOT_nvnDeviceGetWindowOriginMode && id != SLOT_nvnDeviceGetDepthMode;
    NVNdevice *d = object(b, r[0], sizeof *d, 8, write);
    if (!d && (!query || r[0])) return -1;
    switch (id) {
    case SLOT_nvnDeviceGetInteger: {
        int *out = object(b, r[2], sizeof *out, 4, 1);
        if (!out) return -1;
        ((NVNT_nvnDeviceGetInteger)fn)(d, (NVNdeviceInfo)r[1], out);
        if (r[1] <= 1) fprintf(stderr, "[a32] NVN API item %u = %d\n", r[1], *out);
        break;
    }
    case SLOT_nvnDeviceInitialize: {
        const NVNdeviceBuilder *builder = object(b, r[1], sizeof *builder, 4, 0);
        if (!builder) return -1;
        r[0] = ((NVNT_nvnDeviceInitialize)fn)(d, builder);
        fprintf(stderr, "[a32] nvnDeviceInitialize returned %u\n", r[0]);
        break;
    }
    case SLOT_nvnDeviceFinalize: ((NVNT_nvnDeviceFinalize)fn)(d); break;
    case SLOT_nvnDeviceSetWindowOriginMode:
        ((NVNT_nvnDeviceSetWindowOriginMode)fn)(d, (NVNwindowOriginMode)r[1]); break;
    case SLOT_nvnDeviceSetDepthMode:
        ((NVNT_nvnDeviceSetDepthMode)fn)(d, (NVNdepthMode)r[1]); break;
    case SLOT_nvnDeviceGetWindowOriginMode: r[0] = ((NVNT_nvnDeviceGetWindowOriginMode)fn)(d); break;
    case SLOT_nvnDeviceGetDepthMode: r[0] = ((NVNT_nvnDeviceGetDepthMode)fn)(d); break;
    case SLOT_nvnDeviceSetIntermediateShaderCache:
        ((NVNT_nvnDeviceSetIntermediateShaderCache)fn)(d, (int32_t)r[1]); break;
    }
    return 1;
}
