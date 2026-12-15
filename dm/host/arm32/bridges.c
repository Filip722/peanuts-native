// Forced dispatch adapted from seedds/nxnative loader.c and hle_arm32.c.
// See LICENSE-nxnative. Apply to private linked data only, before map_bank.
#include "bridges.h"
#define DM_ARM32_IMPL
#include "arm32.h"
#include <string.h>
#include <strings.h>
#include <stdio.h>

static const struct {
    const char *name, *native;
    enum { A32_NV_INIT, A32_NV_BOOT, A32_VOID, A32_U32, A32_VOID_I32, A32_U32_U32,
           A32_VI_DISPLAY, A32_VI_LAYER, A32_VI_WINDOW, A32_VI_VSYNC } abi;
} table[] = {
#include "a32_forced.inc"
};
enum { COUNT = sizeof table / sizeof table[0] };
_Static_assert(COUNT <= A32_FORCE_LIMIT && A32_FORCE_FIRST + COUNT <= ARM32_HLE_MAX_SLOTS,
               "ARM32 force table overflow");

// The ARM32 loader owns its own modules. Follow PN's SDK version rule
// without passing an unterminated string to atoi.
static unsigned sdk_version(const Module *m) {
    if (m->nseg < 2) return 0;
    const Segment *ro = &m->seg[1];
    const char *p = (const char *)m->data + ro->va, *end = p + ro->bytes;
    for (; end - p >= 19; ++p) {
        if ((*p != 'N' && *p != 'n') || strncasecmp(p, "NintendoSDK_nnSdk-", 18)) continue;
        const char *v = p + 18;
        while (v < end && ((*v >= 'a' && *v <= 'z') || (*v >= 'A' && *v <= 'Z'))) ++v;
        if (v > p + 18 && v < end && *v == '_') ++v;
        unsigned major = 0;
        while (v < end && *v >= '0' && *v <= '9') {
            major = major * 10 + (unsigned)(*v++ - '0');
            if (major > 255) return 0;
        }
        if (major) return major;
    }
    return 0;
}

// a32_load_nso checked relocation ranges, writable destinations, symbol
// indices and immutable metadata. Keep ABS32 addends, local and hidden
// symbols, data symbols, direct branches and translated text untouched.
const char *a32_bind_forced(A32Bindings *bindings, A32Set *set, A32Lookup lookup) {
    *bindings = (A32Bindings){0};
    if (set->count) bindings->sdk_major = sdk_version(&set->modules[set->count - 1]);
    for (size_t i = 0; i < set->count; ++i) {
        Module *m = &set->modules[i];
        for (unsigned plt = 0; plt < 2; ++plt) {
            uint32_t bytes = m->tag[plt ? PLTRELSZ : RELSZ];
            uint32_t base = m->tag[plt ? JMPREL : REL];
            for (uint32_t off = 0; off < bytes; off += 8) {
                const uint8_t *r = m->data + base + off;
                uint32_t info = rd(r + 4), kind = info & 255;
                if (kind != 21 && kind != 22) continue; // GLOB_DAT, JUMP_SLOT
                const uint8_t *sym = m->data + m->tag[SYMTAB] + 16 * (info >> 8);
                if (!(sym[12] >> 4) || (sym[13] & 3)) continue;
                const char *name = (const char *)m->data + m->tag[STRTAB] + rd(sym);
                for (unsigned j = 0; j < COUNT; ++j) {
                    if (strcmp(name, table[j].name)) continue;
                    // Some movie modules use an untyped PLT import for the loader.
                    if ((sym[12] & 15) != 2 && !(table[j].abi == A32_NV_BOOT &&
                        kind == 22 && !(sym[12] & 15) && !sym[14] && !sym[15])) continue;
                    if (!bindings->functions[j]) {
                        bindings->functions[j] = lookup(table[j].native);
                        if (!bindings->functions[j]) return "missing PN ARM32 host binding";
                        ++bindings->count;
                    }
                    uint32_t address = ARM32_HLE_BASE + 4 * (A32_FORCE_FIRST + j);
                    memcpy(m->data + rd(r), &address, sizeof address);
                    break;
                }
            }
        }
    }
    return NULL;
}

// PN provides one static object of each kind. Only opaque 32-bit values
// outside the guest mappings cross the ABI. Never store a host pointer in
// the guest's four-byte out parameter, even temporarily.
static int call_vi(A32Bindings *b, unsigned i, uint32_t *r) {
    const uint32_t display = 0xfffe0001u, layer = 0xfffe0002u, window = 0xfffe0003u;
    int abi = table[i].abi;
    int open = abi == A32_VI_DISPLAY, native = abi == A32_VI_WINDOW;
    void *parent = native ? b->layer : b->display;
    if (!open && (!parent || r[1] != (native ? layer : display))) return -1;
    if (!b->map || !r[0] || (r[0] & 3)) return -1;
    if (abi == A32_VI_VSYNC) return b->map(r[0], 8, 1) ? A32_CALL_VSYNC : -1;
    void *out = b->map(r[0], 4, 1), *obj = NULL;
    if (!out) return -1;
    void *fn = b->functions[i];
    r[0] = open ? ((uint32_t (*)(void **))fn)(&obj)
                : ((uint32_t (*)(void **, void *))fn)(&obj, parent);
    if (r[0]) return 1;
    if (!obj) return -1;
    void **slot = open ? &b->display : native ? &b->native_window : &b->layer;
    if (*slot && *slot != obj) return -1;
    *slot = obj;
    uint32_t token = open ? display : native ? window : layer;
    memcpy(out, &token, sizeof token);
    fprintf(stderr, "[a32] vi::%s ok\n",
            open ? "OpenDefaultDisplay" : native ? "GetNativeWindow" : "CreateLayer");
    return 1;
}

int a32_call_forced(A32Bindings *bindings, uint32_t slot, uint32_t *regs) {
    if (slot >= A32_NVN_FIRST) return a32_call_nvn(bindings, slot, regs);
    unsigned i = slot - A32_FORCE_FIRST;
    if (i >= COUNT || !bindings->functions[i]) return 0;
    void *fn = bindings->functions[i];
    switch (table[i].abi) {
    case A32_VI_DISPLAY: case A32_VI_LAYER: case A32_VI_WINDOW: case A32_VI_VSYNC:
        return call_vi(bindings, i, regs);
    case A32_NV_INIT: {
        if (!bindings->map || !regs[0] || !regs[1]) return -1;
        void *pool = bindings->map(regs[0], regs[1], 1);
        if (!pool) return -1;
        ((void (*)(void *, unsigned long))fn)(pool, (unsigned long)regs[1]);
        fprintf(stderr, "[a32] nv::InitializeGraphics ok (%u bytes)\n", regs[1]);
        break;
    }
    case A32_NV_BOOT: return a32_boot_nvn(bindings, fn, regs);
    case A32_VOID: ((void (*)(void))fn)(); break;
    case A32_U32: regs[0] = ((unsigned (*)(void))fn)(); break;
    case A32_VOID_I32: ((void (*)(int))fn)((int32_t)regs[0]); break;
    case A32_U32_U32: regs[0] = ((unsigned (*)(unsigned))fn)(regs[0]); break;
    }
    return 1;
}
