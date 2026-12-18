// Forced dispatch adapted from seedds/nxnative loader.c and hle_arm32.c.
// See LICENSE-nxnative. Apply to private linked data only, before map_bank.
#include "bridges.h"
#define DM_ARM32_IMPL
#include "arm32.h"
#include <string.h>
#include <pthread.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include "album_png.h"

static const struct {
    const char *name, *native;
    enum { A32_NV_INIT, A32_NV_BOOT, A32_VOID, A32_U32, A32_VOID_I32, A32_U32_U32,
           A32_VI_DISPLAY, A32_VI_LAYER, A32_VI_WINDOW, A32_VI_VSYNC, A32_VI_SCALING,
           A32_VOID_I32_I32, A32_VOID_P32, A32_U32_P32, A32_U8_P32,
           A32_VOID_P32_I32, A32_VOID_P32_P32, A32_U32_P32_P32,
           A32_HID_SET_IDS, A32_HID_STATE_ID, A32_HID_STATES_ID,
           A32_HID_BUF1, A32_HID_BUFN, A32_HID_HANDLES, A32_HID_JOY_SINGLE_OUT,
           A32_HID_BIND_STYLE_EV, A32_HID_COLOR1, A32_HID_COLOR2,
           A32_HID_SHOW_CTRL, A32_HID_SHOW_CTRL0, A32_HID_FUSION_GET,
           A32_HID_FUSION_SET, A32_HID_SEVEN_INIT, A32_HID_VIB_SEND,
           A32_HID_VIB_SENDS, A32_HID_DETAIL_BUF1, A32_HID_DETAIL_BUFN,
           A32_HID_DETAIL_STATE_ID, A32_HID_DETAIL_STATES_ID,
           A32_HID_DETAIL_OUT32, A32_HID_DETAIL_OUT32_ID,
           A32_HID_DETAIL_OUT8, A32_HID_DETAIL_OUT8_ID,
           A32_HID_DETAIL_OUT8_ID_U8, A32_HID_DETAIL_VIB_SEND,
           A32_HID_DETAIL_OK, A32_U64, A32_SRET_U64, A32_U32_P32W,
           A32_VOID_P32W_P32W, A32_VOID_BUF_SZ, A32_OE_POP_LAUNCH,
           A32_OE_MSG_EV, A32_VOID_F32_F32, A32_U32_P32_P64, A32_U32_P64_P32,
           A32_SRET_U64_I32, A32_SRET_U64_P64, A32_RES_BUF1, A32_VOID_OBJ,
           A32_MII_GET, A32_U32_OBJ, A32_U32_OBJ_I32, A32_VOID_OBJ_I32, A32_U32_OBJ2,
           A32_U32_OBJ4, A32_U32_OBJ3_U64, A32_U32_OBJ4_U64, A32_U32_OBJ5_U64, A32_ALBUM_SAVE5, A32_ALBUM_SAVE4,
           A32_VOID_U64, A32_U32_P32W_OPT, A32_DIAG_PUT, A32_DIAG_BT,
           A32_DIAG_SYM, A32_TIME_TO_CAL, A32_TIME_TO_CAL_RULE,
           A32_TIME_LOAD_RULE, A32_TIME_SPAN_BETWEEN, A32_TIME_USER_DIFF,
           A32_TIME_TO_POSIX, A32_TIME_TO_POSIX_RULE, A32_TIME_CLAIM_BENEFIT,
           A32_ACC_LIST, A32_ACC_POP, A32_ACC_SHOW_SEL, A32_RES_OUT24_IN16,
           A32_RES_OUT16_IN24, A32_RES_OUT33_IN16, A32_RES_OUT1_IN16,
           A32_RES_OUT1_IN24, A32_ACC_LOAD_TOK, A32_ACC_NA_GET_STR,
           A32_ACC_LOAD_IMAGE, A32_ACC_AC_HAS_DONE, A32_ACC_AC_MOVE,
           A32_SYS_EVENT_R0_UNSIG, A32_SYS_EVENT_R1_SIG, A32_AOC_LIST,
           A32_SK_INIT4, A32_NIFM_IP_CFG, A32_RES_IN16, A32_RES_U64_IN16,
           A32_RES_OUT64_OUT64, A32_RES_OUT64_OUT64_I32,
           A32_RES_OUT64_OUT64_IN16, A32_RES_OUT32_OUT64,
           A32_RES_IN16_I64_I64, A32_RES_I64_I64, A32_RES_I32_I64_I64,
           A32_RES_OUT1_STR } abi;
    unsigned aux;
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
    const uint32_t display = A32_VI_DISPLAY_TOKEN, layer = A32_VI_LAYER_TOKEN,
                   window = A32_VI_WINDOW_TOKEN;
    int abi = table[i].abi;
    if (abi == A32_VI_SCALING) {
        if (!b->layer || r[0] != layer) return -1;
        r[0] = ((uint32_t (*)(void *, int))b->functions[i])(b->layer, (int)r[1]);
        return 1;
    }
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

static void *map_guest(A32Bindings *b, uint32_t addr, uint32_t bytes, unsigned align, int write) {
    if (!b->map || !addr || (align > 1 && (addr % align))) return NULL;
    return b->map(addr, bytes, write);
}

static int album_save(A32Bindings *b, uint32_t image, uint32_t n, int image_size) {
    static unsigned logged;
    const char *env = getenv("DM_A32_ALBUM");
    if (env && env[0] == '0') return -1;
    const uint32_t need = (uint32_t)A32_ALBUM_W * A32_ALBUM_H * 4;
    const uint8_t *rgba = n >= need ? map_guest(b, image, need, 1, 0) : NULL;
    char path[600];
    int rc = a32_album_save(rgba, n, image_size, path, sizeof path);
    if (logged++ < 16) {
        if (rc == 0) fprintf(stderr, "[a32] album: picture saved to %s\n", path);
        else fprintf(stderr, "[a32] album: picture 0x%x (%u bytes, image size %d) not saved\n", image, n, image_size);
    }
    return rc;
}

int a32_slot_is_read_only(uint32_t slot) {
    if (slot >= A32_NVN_FIRST) return a32_slot_is_read_only_cmd(slot);
    unsigned i = slot - A32_FORCE_FIRST;
    if (i >= COUNT) return 0;
    switch (table[i].abi) {
    case A32_NV_INIT: case A32_NV_BOOT:
    case A32_VI_DISPLAY: case A32_VI_LAYER: case A32_VI_WINDOW: case A32_VI_VSYNC: case A32_VI_SCALING:
        return 0;
    default: return 1;
    }
}

static int call_service(A32Bindings *bindings, uint32_t slot, uint32_t *regs, uint8_t *vfp);

// The name of a forced (service) slot, for DM_A32_TRACE; NULL for an NVN slot or one past the table
const char *a32_forced_name(uint32_t slot) {
    unsigned i = slot - A32_FORCE_FIRST;
    return slot >= A32_FORCE_FIRST && i < COUNT ? table[i].name : NULL;
}

int a32_call_forced_wait(A32Bindings *bindings, uint32_t slot, uint32_t *regs, uint8_t *vfp, A32WaitOp *wait) {
    if (slot >= A32_NVN_FIRST) return a32_call_nvn_wait(bindings, slot, regs, vfp, wait);
    // Native services may share state with each other. Keep their old
    // serialization without excluding unrelated NVN recording threads.
    static pthread_mutex_t service_mu = PTHREAD_MUTEX_INITIALIZER;
    int shared = wait && wait->read_only;
    if (shared) pthread_mutex_lock(&service_mu);
    int rc = call_service(bindings, slot, regs, vfp);
    if (shared) pthread_mutex_unlock(&service_mu);
    return rc;
}

static int call_service(A32Bindings *bindings, uint32_t slot, uint32_t *regs, uint8_t *vfp) {
    unsigned i = slot - A32_FORCE_FIRST;
    if (i >= COUNT || !bindings->functions[i]) return 0;
    void *fn = bindings->functions[i];
    unsigned aux = table[i].aux;
#ifdef NX_ARM32_PREPARED
    if (!__atomic_load_n(&bindings->forced_logged[i], __ATOMIC_RELAXED) &&
        !__atomic_exchange_n(&bindings->forced_logged[i], 1, __ATOMIC_RELAXED)) {
        fprintf(stderr, "[a32] forced %s\n", table[i].name);
    }
#endif
    switch (table[i].abi) {
    case A32_VI_DISPLAY: case A32_VI_LAYER: case A32_VI_WINDOW: case A32_VI_VSYNC: case A32_VI_SCALING:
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
    case A32_VOID_I32_I32: ((void (*)(int, int))fn)((int32_t)regs[0], (int32_t)regs[1]); break;
    case A32_VOID_P32: {
        const uint32_t *p = map_guest(bindings, regs[0], 4, 4, 0);
        if (!p) return -1;
        ((void (*)(const uint32_t *))fn)(p);
        break;
    }
    case A32_U32_P32: {
        const uint32_t *p = map_guest(bindings, regs[0], 4, 4, 0);
        if (!p) return -1;
        regs[0] = ((uint32_t (*)(const uint32_t *))fn)(p);
        break;
    }
    case A32_U8_P32: {
        const uint32_t *p = map_guest(bindings, regs[0], 4, 4, 0);
        if (!p) return -1;
        regs[0] = ((uint8_t (*)(const uint32_t *))fn)(p);
        break;
    }
    case A32_VOID_P32_I32: {
        const uint32_t *p = map_guest(bindings, regs[0], 4, 4, 0);
        if (!p) return -1;
        ((void (*)(const uint32_t *, int))fn)(p, (int32_t)regs[1]);
        break;
    }
    case A32_VOID_P32_P32: case A32_U32_P32_P32: {
        const uint32_t *a = map_guest(bindings, regs[0], 4, 4, 0);
        const uint32_t *c = map_guest(bindings, regs[1], 4, 4, 0);
        if (!a || !c) return -1;
        if (table[i].abi == A32_VOID_P32_P32)
            ((void (*)(const uint32_t *, const uint32_t *))fn)(a, c);
        else regs[0] = ((uint32_t (*)(const uint32_t *, const uint32_t *))fn)(a, c);
        break;
    }
    case A32_HID_SET_IDS: {
        uint32_t n = regs[1];
        if (n > 16) return -1;
        const uint32_t *ids = n ? map_guest(bindings, regs[0], n * 4u, 4, 0) : NULL;
        if (n && !ids) return -1;
        ((void (*)(const uint32_t *, uint64_t))fn)(ids, (uint64_t)n);
        break;
    }
    case A32_HID_STATE_ID: {
        if (!aux || aux > 128) return -1;
        void *dst = map_guest(bindings, regs[0], aux, 4, 1);
        const uint32_t *id = map_guest(bindings, regs[1], 4, 4, 0);
        if (!dst || !id) return -1;
        _Alignas(8) uint8_t tmp[128];
        ((void (*)(void *, const uint32_t *))fn)(tmp, id);
        memcpy(dst, tmp, aux);
        break;
    }
    case A32_HID_STATES_ID: {
        int32_t n = (int32_t)regs[1];
        const uint32_t *id = map_guest(bindings, regs[2], 4, 4, 0);
        if (!aux || n < 0 || n > 64 || !id) return -1;
        if (!n) { regs[0] = 0; break; }
        uint32_t total = (uint32_t)n * aux;
        void *dst = map_guest(bindings, regs[0], total, 4, 1);
        if (!dst) return -1;
        _Alignas(8) uint8_t stack_buf[2048];
        uint8_t *tmp = total <= sizeof stack_buf ? stack_buf : malloc(total);
        if (!tmp) return -1;
        int got = ((int (*)(void *, int, const uint32_t *))fn)(tmp, n, id);
        memcpy(dst, tmp, total);
        if (tmp != stack_buf) free(tmp);
        regs[0] = (uint32_t)got;
        break;
    }
    case A32_HID_BUF1: {
        if (!aux || aux > 4096) return -1;
        void *dst = map_guest(bindings, regs[0], aux, 1, 1);
        if (!dst) return -1;
        _Alignas(8) uint8_t stack_buf[1024];
        uint8_t *tmp = aux <= sizeof stack_buf ? stack_buf : malloc(aux);
        if (!tmp) return -1;
        memcpy(tmp, dst, aux);
        ((void (*)(void *))fn)(tmp);
        memcpy(dst, tmp, aux);
        if (tmp != stack_buf) free(tmp);
        break;
    }
    case A32_HID_BUFN: {
        int32_t n = (int32_t)regs[1];
        if (!aux || n < 0 || n > 64) return -1;
        if (!n) { regs[0] = 0; break; }
        uint32_t total = (uint32_t)n * aux;
        void *dst = map_guest(bindings, regs[0], total, 1, 1);
        if (!dst) return -1;
        _Alignas(8) uint8_t stack_buf[2048];
        uint8_t *tmp = total <= sizeof stack_buf ? stack_buf : malloc(total);
        if (!tmp) return -1;
        int got = ((int (*)(void *, int))fn)(tmp, n);
        memcpy(dst, tmp, total);
        if (tmp != stack_buf) free(tmp);
        regs[0] = (uint32_t)got;
        break;
    }
    case A32_HID_HANDLES: {
        int32_t n = (int32_t)regs[1];
        const uint32_t *id = map_guest(bindings, regs[2], 4, 4, 0);
        if (n < 0 || n > 64 || !id) return -1;
        uint32_t *out = n ? map_guest(bindings, regs[0], (uint32_t)n * 4u, 4, 1) : NULL;
        if (n && !out) return -1;
        regs[0] = (uint32_t)((int (*)(uint32_t *, int, const uint32_t *, uint32_t))fn)(out, n, id, regs[3]);
        break;
    }
    case A32_HID_JOY_SINGLE_OUT: {
        uint32_t *out = map_guest(bindings, regs[0], 4, 4, 1);
        const uint32_t *id = map_guest(bindings, regs[1], 4, 4, 0);
        if (!out || !id) return -1;
        regs[0] = (uint32_t)((int (*)(uint32_t *, const uint32_t *, int))fn)(out, id, (int32_t)regs[2]);
        break;
    }
    case A32_HID_BIND_STYLE_EV:
        if (!map_guest(bindings, regs[0], 4, 4, 0) || !map_guest(bindings, regs[1], 8, 4, 1)) return -1;
        return A32_CALL_HID_EVENT;
    case A32_HID_COLOR1: {
        uint32_t *c = map_guest(bindings, regs[0], 8, 4, 1);
        const uint32_t *id = map_guest(bindings, regs[1], 4, 4, 0);
        if (!c || !id) return -1;
        regs[0] = ((uint32_t (*)(uint32_t *, const uint32_t *))fn)(c, id);
        break;
    }
    case A32_HID_COLOR2: {
        uint32_t *l = map_guest(bindings, regs[0], 8, 4, 1);
        uint32_t *ri = map_guest(bindings, regs[1], 8, 4, 1);
        const uint32_t *id = map_guest(bindings, regs[2], 4, 4, 0);
        if (!l || !ri || !id) return -1;
        regs[0] = ((uint32_t (*)(uint32_t *, uint32_t *, const uint32_t *))fn)(l, ri, id);
        break;
    }
    case A32_HID_SHOW_CTRL: case A32_HID_SHOW_CTRL0: {
        int has_info = table[i].abi == A32_HID_SHOW_CTRL;
        int32_t *info = has_info ? map_guest(bindings, regs[0], 8, 4, 1) : NULL;
        if (has_info && !info) return -1;
        uint32_t arg_addr = has_info ? regs[1] : regs[0];
        uint8_t arg_buf[0x430];
        memset(arg_buf, 0, sizeof arg_buf);
        const int8_t *arg_ptr = NULL;
        if (arg_addr) {
            const uint8_t *hdr = map_guest(bindings, arg_addr, 0x28, 1, 0);
            if (!hdr) return -1;
            memcpy(arg_buf, hdr, 0x28);
            if (hdr[0x27]) {
                const uint8_t *full = map_guest(bindings, arg_addr, sizeof arg_buf, 1, 0);
                if (!full) return -1;
                memcpy(arg_buf, full, sizeof arg_buf);
            }
            arg_ptr = (const int8_t *)arg_buf;
        }
        regs[0] = has_info ? ((uint32_t (*)(int32_t *, const int8_t *))fn)(info, arg_ptr)
                           : ((uint32_t (*)(const int8_t *))fn)(arg_ptr);
        break;
    }
    case A32_HID_FUSION_GET: {
        float *a = map_guest(bindings, regs[0], 4, 4, 1);
        float *c = map_guest(bindings, regs[1], 4, 4, 1);
        const uint32_t *h = map_guest(bindings, regs[2], 4, 4, 0);
        if (!a || !c || !h) return -1;
        ((void (*)(float *, float *, const uint32_t *))fn)(a, c, h);
        break;
    }
    case A32_HID_FUSION_SET: {
        const uint32_t *h = map_guest(bindings, regs[0], 4, 4, 0);
        if (!h || !vfp) return -1;
        float f[2];
        memcpy(f, vfp, sizeof f);
        ((void (*)(const uint32_t *, float, float))fn)(h, f[0], f[1]);
        break;
    }
    case A32_HID_SEVEN_INIT: {
        void *buf = regs[1] ? map_guest(bindings, regs[0], regs[1], 1, 1) : NULL;
        if (regs[1] && !buf) return -1;
        regs[0] = ((uint32_t (*)(void *, size_t))fn)(buf, (size_t)regs[1]);
        break;
    }
    case A32_HID_VIB_SEND: {
        const uint32_t *h = map_guest(bindings, regs[0], 4, 4, 0);
        const void *v = map_guest(bindings, regs[1], 16, 4, 0);
        if (!h || !v) return -1;
        ((void (*)(const uint32_t *, const void *))fn)(h, v);
        break;
    }
    case A32_HID_VIB_SENDS: {
        int32_t n = (int32_t)regs[2];
        if (n < 0 || n > 64) return -1;
        const uint32_t *h = n ? map_guest(bindings, regs[0], (uint32_t)n * 4u, 4, 0) : NULL;
        const void *v = n ? map_guest(bindings, regs[1], (uint32_t)n * 16u, 4, 0) : NULL;
        if (n && (!h || !v)) return -1;
        regs[0] = ((uint32_t (*)(const uint32_t *, const void *, int))fn)(h, v, n);
        break;
    }
    case A32_HID_DETAIL_BUF1: {
        if (!aux || aux > 4096) return -1;
        void *dst = map_guest(bindings, regs[0], aux, 4, 1);
        if (!dst) return -1;
        _Alignas(8) uint8_t stack_buf[1024];
        uint8_t *tmp = aux <= sizeof stack_buf ? stack_buf : malloc(aux);
        if (!tmp) return -1;
        memcpy(tmp, dst, aux);
        ((void (*)(void *))fn)(tmp);
        memcpy(dst, tmp, aux);
        if (tmp != stack_buf) free(tmp);
        regs[0] = 0;
        break;
    }
    case A32_HID_DETAIL_BUFN: {
        int32_t *out_n = map_guest(bindings, regs[0], 4, 4, 1);
        int32_t n = (int32_t)regs[2];
        if (!out_n || !aux || n < 0 || n > 64) return -1;
        if (!n) { *out_n = 0; regs[0] = 0; break; }
        uint32_t total = (uint32_t)n * aux;
        void *dst = map_guest(bindings, regs[1], total, 4, 1);
        if (!dst) return -1;
        _Alignas(8) uint8_t stack_buf[2048];
        uint8_t *tmp = total <= sizeof stack_buf ? stack_buf : malloc(total);
        if (!tmp) return -1;
        *out_n = ((int (*)(void *, int))fn)(tmp, n);
        memcpy(dst, tmp, total);
        if (tmp != stack_buf) free(tmp);
        regs[0] = 0;
        break;
    }
    case A32_HID_DETAIL_STATE_ID: {
        if (!aux || aux > 128) return -1;
        void *dst = map_guest(bindings, regs[0], aux, 4, 1);
        const uint32_t *id = map_guest(bindings, regs[1], 4, 4, 0);
        if (!dst || !id) return -1;
        _Alignas(8) uint8_t tmp[128];
        ((void (*)(void *, const uint32_t *))fn)(tmp, id);
        memcpy(dst, tmp, aux);
        regs[0] = 0;
        break;
    }
    case A32_HID_DETAIL_STATES_ID: {
        int32_t *out_n = map_guest(bindings, regs[0], 4, 4, 1);
        int32_t n = (int32_t)regs[2];
        const uint32_t *id = map_guest(bindings, regs[3], 4, 4, 0);
        if (!out_n || !aux || n < 0 || n > 64 || !id) return -1;
        if (!n) { *out_n = 0; regs[0] = 0; break; }
        uint32_t total = (uint32_t)n * aux;
        void *dst = map_guest(bindings, regs[1], total, 4, 1);
        if (!dst) return -1;
        _Alignas(8) uint8_t stack_buf[2048];
        uint8_t *tmp = total <= sizeof stack_buf ? stack_buf : malloc(total);
        if (!tmp) return -1;
        *out_n = ((int (*)(void *, int, const uint32_t *))fn)(tmp, n, id);
        memcpy(dst, tmp, total);
        if (tmp != stack_buf) free(tmp);
        regs[0] = 0;
        break;
    }
    case A32_HID_DETAIL_OUT32: {
        uint32_t *out = map_guest(bindings, regs[0], 4, 4, 1);
        if (!out) return -1;
        *out = ((uint32_t (*)(void))fn)();
        regs[0] = 0;
        break;
    }
    case A32_HID_DETAIL_OUT32_ID: {
        uint32_t *out = map_guest(bindings, regs[0], 4, 4, 1);
        const uint32_t *id = map_guest(bindings, regs[1], 4, 4, 0);
        if (!out || !id) return -1;
        *out = ((uint32_t (*)(const uint32_t *))fn)(id);
        regs[0] = 0;
        break;
    }
    case A32_HID_DETAIL_OUT8: {
        uint8_t *out = map_guest(bindings, regs[0], 1, 1, 1);
        if (!out) return -1;
        *out = (uint8_t)(((unsigned (*)(void))fn)() != 0);
        regs[0] = 0;
        break;
    }
    case A32_HID_DETAIL_OUT8_ID: case A32_HID_DETAIL_OUT8_ID_U8: {
        uint8_t *out = map_guest(bindings, regs[0], 1, 1, 1);
        const uint32_t *id = map_guest(bindings, regs[1], 4, 4, 0);
        if (!out || !id) return -1;
        *out = table[i].abi == A32_HID_DETAIL_OUT8_ID_U8
             ? ((uint8_t (*)(const uint32_t *))fn)(id)
             : (uint8_t)(((unsigned (*)(const uint32_t *))fn)(id) != 0);
        regs[0] = 0;
        break;
    }
    case A32_HID_DETAIL_VIB_SEND: {
        const uint32_t *h = map_guest(bindings, regs[0], 4, 4, 0);
        const void *v = map_guest(bindings, regs[1], 16, 4, 0);
        if (!h || !v) return -1;
        ((void (*)(const uint32_t *, const void *))fn)(h, v);
        regs[0] = 0;
        break;
    }
    case A32_HID_DETAIL_OK:
        regs[0] = 0;
        break;
    case A32_U64: {
        uint64_t v = ((uint64_t (*)(void))fn)();
        regs[0] = (uint32_t)v;
        regs[1] = (uint32_t)(v >> 32);
        break;
    }
    case A32_SRET_U64: {
        // AAPCS32 returns composite types > 4 bytes (e.g. nn::settings::LanguageCode)
        // via a hidden sret pointer in r0, preserving r0 on return.
        void *dst = map_guest(bindings, regs[0], 8, 1, 1);
        if (!dst) return -1;
        uint64_t v = ((uint64_t (*)(void))fn)();
        memcpy(dst, &v, sizeof v);
        break;
    }
    case A32_U32_P32W: {
        uint32_t *out = map_guest(bindings, regs[0], 4, 4, 1);
        if (!out) return -1;
        regs[0] = ((unsigned (*)(uint32_t *))fn)(out);
        break;
    }
    case A32_VOID_P32W_P32W: {
        int *a = map_guest(bindings, regs[0], 4, 4, 1);
        int *c = map_guest(bindings, regs[1], 4, 4, 1);
        if (!a || !c) return -1;
        ((void (*)(int *, int *))fn)(a, c);
        break;
    }
    case A32_VOID_BUF_SZ: {
        void *buf = regs[1] ? map_guest(bindings, regs[0], regs[1], 1, 1) : NULL;
        if (regs[1] && !buf) return -1;
        ((void (*)(void *, size_t))fn)(buf, (size_t)regs[1]);
        break;
    }
    case A32_OE_POP_LAUNCH: {
        uint32_t *out = map_guest(bindings, regs[0], 4, 4, 1);
        uint8_t *buf = regs[2] ? map_guest(bindings, regs[1], regs[2], 1, 1) : NULL;
        if (!out || (regs[2] && !buf)) return -1;
        size_t got = 0;
        unsigned ok = ((unsigned (*)(size_t *, uint8_t *, size_t))fn)(&got, buf, (size_t)regs[2]);
        *out = got > UINT32_MAX ? UINT32_MAX : (uint32_t)got;
        regs[0] = ok;
        break;
    }
    case A32_OE_MSG_EV:
        return A32_CALL_OE_MSG_EV;
    case A32_VOID_F32_F32: {
        if (!vfp) return -1;
        float f[2];
        memcpy(f, vfp, sizeof f);
        ((void (*)(float, float))fn)(f[0], f[1]);
        break;
    }
    case A32_U32_P32_P64: {
        const int32_t *a = map_guest(bindings, regs[0], 4, 4, 0);
        const char *c = map_guest(bindings, regs[1], 8, 1, 0);
        if (!a || !c) return -1;
        regs[0] = ((unsigned (*)(const int32_t *, const char *))fn)(a, c);
        break;
    }
    case A32_U32_P64_P32: {
        const char *a = map_guest(bindings, regs[0], 8, 1, 0);
        const int32_t *c = map_guest(bindings, regs[1], 4, 4, 0);
        if (!a || !c) return -1;
        regs[0] = ((unsigned (*)(const char *, const int32_t *))fn)(a, c);
        break;
    }
    case A32_SRET_U64_I32: {
        void *dst = map_guest(bindings, regs[0], 8, 1, 1);
        if (!dst) return -1;
        uint64_t v = ((uint64_t (*)(int))fn)((int32_t)regs[1]);
        memcpy(dst, &v, sizeof v);
        break;
    }
    case A32_SRET_U64_P64: {
        void *dst = map_guest(bindings, regs[0], 8, 1, 1);
        const void *src = map_guest(bindings, regs[1], 8, 1, 0);
        if (!dst || !src) return -1;
        _Alignas(8) uint64_t in = 0;
        memcpy(&in, src, sizeof in);
        uint64_t v = ((uint64_t (*)(const void *))fn)(&in);
        memcpy(dst, &v, sizeof v);
        break;
    }
    case A32_RES_BUF1: {
        if (!aux || aux > 512) return -1;
        void *dst = map_guest(bindings, regs[0], aux, 1, 1);
        if (!dst) return -1;
        _Alignas(8) uint8_t tmp[512];
        memcpy(tmp, dst, aux);
        regs[0] = ((uint32_t (*)(void *))fn)(tmp);
        memcpy(dst, tmp, aux);
        break;
    }
    case A32_VOID_OBJ:
        ((void (*)(void *))fn)(NULL);
        break;
    case A32_MII_GET: {
        const uint32_t *src = map_guest(bindings, regs[13], 4, 4, 0);
        int *out = map_guest(bindings, regs[1], 4, 4, 1);
        if (!src || !out || regs[3] > INT32_MAX / aux) return -1;
        void *buf = regs[3] ? map_guest(bindings, regs[2], regs[3] * aux, 4, 1) : NULL;
        if (regs[3] && !buf) return -1;
        regs[0] = ((uint32_t (*)(void *, int *, void *, int, int))fn)(NULL, out, buf, (int)regs[3], (int)*src);
        break;
    }
    case A32_U32_OBJ:
        regs[0] = ((uint32_t (*)(void *))fn)(NULL);
        break;
    case A32_U32_OBJ_I32:
        regs[0] = ((uint32_t (*)(void *, int))fn)(NULL, (int32_t)regs[1]);
        break;
    case A32_VOID_OBJ_I32:
        ((void (*)(const void *, int))fn)(NULL, (int32_t)regs[1]);
        break;
    case A32_U32_OBJ2:
        regs[0] = ((uint32_t (*)(void *, const void *))fn)(NULL, NULL);
        break;
    case A32_U32_OBJ4:
        regs[0] = ((uint32_t (*)(void *, const void *, const void *, const void *))fn)(NULL, NULL, NULL, NULL);
        break;
    case A32_U32_OBJ3_U64:
        regs[0] = ((uint32_t (*)(const void *, const void *, uint64_t))fn)(NULL, NULL, (uint64_t)regs[2]);
        break;
    case A32_U32_OBJ4_U64:
        regs[0] = ((uint32_t (*)(void *, const void *, void *, uint64_t))fn)(NULL, NULL, NULL, (uint64_t)regs[3]);
        break;
    // nn::album::SaveScreenshot(image, size, ImageSize, [ImageOrientation,] AlbumReportOption):
    // the picture is saved as a PNG under $HOME/album/<title> (album_png.h). Pikmin 3 Deluxe's
    // camera drops its photo when the album refuses it. DM_A32_ALBUM=0, a picture of another
    // size, or a failed write falls to the shared host's refusal. The last argument of the
    // 5-argument form is on the stack.
    case A32_ALBUM_SAVE5:
    case A32_ALBUM_SAVE4: {
        int save5 = table[i].abi == A32_ALBUM_SAVE5;
        const uint32_t *sp0 = save5 ? map_guest(bindings, regs[13], 4, 4, 0) : NULL;
        if (save5 && !sp0) return -1;
        if (album_save(bindings, regs[0], regs[1], (int32_t)regs[2]) == 0) {
            regs[0] = 0;
            break;
        }
        regs[0] = save5 ? ((uint32_t (*)(const void *, size_t, int, int, int))fn)(
                              NULL, regs[1], (int32_t)regs[2], (int32_t)regs[3], (int32_t)*sp0)
                        : ((uint32_t (*)(const void *, size_t, int, int))fn)(
                              NULL, regs[1], (int32_t)regs[2], (int32_t)regs[3]);
        break;
    }
    case A32_U32_OBJ5_U64:
        regs[0] = ((uint32_t (*)(void *, const void *, const void *, void *, uint64_t))fn)(NULL, NULL, NULL, NULL, 0);
        break;
    case A32_VOID_U64:
        ((void (*)(uint64_t))fn)((uint64_t)regs[0] | ((uint64_t)regs[1] << 32));
        break;
    case A32_U32_P32W_OPT: {
        uint32_t *out = regs[0] ? map_guest(bindings, regs[0], 4, 4, 1) : NULL;
        if (regs[0] && !out) return -1;
        regs[0] = ((uint32_t (*)(uint32_t *))fn)(out);
        break;
    }
    case A32_DIAG_PUT: {
        uint32_t n = regs[2] > 4096u ? 4096u : regs[2];
        const char *s = (regs[1] && n) ? map_guest(bindings, regs[1], n, 1, 0) : NULL;
        if (regs[1] && n && !s) return -1;
        ((void (*)(const void *, const char *, size_t))fn)(NULL, s, (size_t)n);
        break;
    }
    case A32_DIAG_BT:
        regs[0] = (uint32_t)((int (*)(uint64_t *, int))fn)(NULL, (int32_t)regs[1]);
        break;
    case A32_DIAG_SYM: {
        char *buf = (regs[0] && regs[1]) ? map_guest(bindings, regs[0], 1, 1, 1) : NULL;
        if (regs[0] && regs[1] && !buf) return -1;
        regs[0] = (uint32_t)((uint64_t (*)(char *, size_t, uint64_t))fn)(buf, buf ? 1u : 0u, (uint64_t)regs[2]);
        break;
    }
    case A32_TIME_TO_CAL: case A32_TIME_TO_CAL_RULE: {
        void *ct_dst = regs[0] ? map_guest(bindings, regs[0], 8, 1, 1) : NULL;
        void *ai_dst = regs[1] ? map_guest(bindings, regs[1], 24, 4, 1) : NULL;
        const void *pt_src = map_guest(bindings, regs[2], 8, 4, 0);
        if ((regs[0] && !ct_dst) || (regs[1] && !ai_dst) || !pt_src) return -1;
        _Alignas(8) int64_t pt = 0;
        memcpy(&pt, pt_src, sizeof pt);
        _Alignas(8) uint8_t ct_tmp[8] = {0}, ai_tmp[24] = {0};
        regs[0] = table[i].abi == A32_TIME_TO_CAL
            ? ((uint32_t (*)(void *, void *, const int64_t *))fn)(
                  ct_dst ? ct_tmp : NULL, ai_dst ? ai_tmp : NULL, &pt)
            : ((uint32_t (*)(void *, void *, const int64_t *, const void *))fn)(
                  ct_dst ? ct_tmp : NULL, ai_dst ? ai_tmp : NULL, &pt, NULL);
        if (ct_dst) memcpy(ct_dst, ct_tmp, sizeof ct_tmp);
        if (ai_dst) memcpy(ai_dst, ai_tmp, sizeof ai_tmp);
        break;
    }
    case A32_TIME_LOAD_RULE: {
        const char *src = regs[1] ? map_guest(bindings, regs[1], 0x24, 1, 0) : NULL;
        if (regs[1] && !src) return -1;
        char name[0x25] = {0};
        if (src) memcpy(name, src, 0x24);
        regs[0] = ((uint32_t (*)(void *, const char *))fn)(NULL, src ? name : NULL);
        break;
    }
    case A32_TIME_SPAN_BETWEEN: {
        void *out_dst = map_guest(bindings, regs[0], 8, 4, 1);
        const void *a_src = map_guest(bindings, regs[1], 0xd0, 4, 0);
        const void *b_src = map_guest(bindings, regs[2], 0xd0, 4, 0);
        if (!out_dst || !a_src || !b_src) return -1;
        _Alignas(8) uint8_t a_tmp[0xd0], b_tmp[0xd0];
        memcpy(a_tmp, a_src, sizeof a_tmp);
        memcpy(b_tmp, b_src, sizeof b_tmp);
        int64_t span = 0;
        unsigned ok = ((unsigned (*)(int64_t *, const uint8_t *, const uint8_t *))fn)(&span, a_tmp, b_tmp);
        if (ok) memcpy(out_dst, &span, sizeof span);
        regs[0] = ok;
        break;
    }
    case A32_TIME_USER_DIFF: {
        void *sret = map_guest(bindings, regs[0], 8, 4, 1);
        const void *a_src = map_guest(bindings, regs[1], 0xd0, 4, 0);
        const void *b_src = map_guest(bindings, regs[2], 0xd0, 4, 0);
        if (!sret || !a_src || !b_src) return -1;
        _Alignas(8) uint8_t a_tmp[0xd0], b_tmp[0xd0];
        memcpy(a_tmp, a_src, sizeof a_tmp);
        memcpy(b_tmp, b_src, sizeof b_tmp);
        int64_t diff = ((int64_t (*)(const uint8_t *, const uint8_t *))fn)(a_tmp, b_tmp);
        memcpy(sret, &diff, sizeof diff);
        break;
    }
    case A32_TIME_TO_POSIX: case A32_TIME_TO_POSIX_RULE: {
        int *cnt = regs[0] ? map_guest(bindings, regs[0], 4, 4, 1) : NULL;
        int32_t n = (int32_t)regs[2];
        const void *ct_src = map_guest(bindings, regs[3], 8, 1, 0);
        if ((regs[0] && !cnt) || n < 0 || n > 64 || !ct_src) return -1;
        void *out_dst = (n > 0 && regs[1]) ? map_guest(bindings, regs[1], (uint32_t)n * 8u, 4, 1) : NULL;
        if (n > 0 && regs[1] && !out_dst) return -1;
        _Alignas(8) uint8_t ct_tmp[8];
        memcpy(ct_tmp, ct_src, sizeof ct_tmp);
        _Alignas(8) int64_t out_tmp[64];
        if (out_dst) memcpy(out_tmp, out_dst, (uint32_t)n * 8u);
        regs[0] = table[i].abi == A32_TIME_TO_POSIX
            ? ((uint32_t (*)(int *, int64_t *, int, const void *))fn)(cnt, out_dst ? out_tmp : NULL, n, ct_tmp)
            : ((uint32_t (*)(int *, int64_t *, int, const void *, const void *))fn)(
                  cnt, out_dst ? out_tmp : NULL, n, ct_tmp, NULL);
        if (out_dst) memcpy(out_dst, out_tmp, (uint32_t)n * 8u);
        break;
    }
    case A32_TIME_CLAIM_BENEFIT:
        regs[0] = (uint32_t)((int (*)(void *, const void *, const void *, int64_t, const void *))fn)(
            NULL, NULL, NULL, 0, NULL);
        break;
    case A32_ACC_LIST: case A32_ACC_POP: {
        int *out_n = map_guest(bindings, regs[0], 4, 4, 1);
        int32_t max = (int32_t)regs[2];
        if (!out_n || !aux || aux > 24 || max < 0 || max > 64) return -1;
        uint32_t total = (uint32_t)max * aux;
        void *dst = (max > 0 && regs[1]) ? map_guest(bindings, regs[1], total, 4, 1) : NULL;
        if (max > 0 && regs[1] && !dst) return -1;
        _Alignas(8) uint8_t tmp[64 * 24];
        if (dst) memcpy(tmp, dst, total);
        if (table[i].abi == A32_ACC_LIST)
            regs[0] = ((uint32_t (*)(int *, void *, int))fn)(out_n, dst ? tmp : NULL, max);
        else
            ((void (*)(int *, void *, int))fn)(out_n, dst ? tmp : NULL, max);
        if (dst) memcpy(dst, tmp, total);
        break;
    }
    case A32_ACC_SHOW_SEL: {
        void *dst = map_guest(bindings, regs[0], 16, 4, 1);
        const void *set_src = regs[1] ? map_guest(bindings, regs[1], 0x81, 1, 0) : NULL;
        if (!dst || (regs[1] && !set_src)) return -1;
        _Alignas(8) uint8_t set_tmp[0x88] = {0}, out_tmp[16] = {0};
        if (set_src) memcpy(set_tmp, set_src, 0x81);
        regs[0] = ((uint32_t (*)(void *, const void *))fn)(out_tmp, set_src ? set_tmp : NULL);
        if (!regs[0]) memcpy(dst, out_tmp, sizeof out_tmp);
        break;
    }
    case A32_RES_OUT24_IN16: case A32_RES_OUT16_IN24: case A32_RES_OUT33_IN16:
    case A32_RES_OUT1_IN16: case A32_RES_OUT1_IN24: {
        uint32_t out_sz = table[i].abi == A32_RES_OUT24_IN16 ? 24u :
                          table[i].abi == A32_RES_OUT16_IN24 ? 16u :
                          table[i].abi == A32_RES_OUT33_IN16 ? 33u : 1u;
        uint32_t in_sz = (table[i].abi == A32_RES_OUT16_IN24 || table[i].abi == A32_RES_OUT1_IN24) ? 24u : 16u;
        void *dst = map_guest(bindings, regs[0], out_sz, 1, 1);
        const void *src = map_guest(bindings, regs[1], in_sz, 4, 0);
        if (!dst || !src) return -1;
        _Alignas(8) uint8_t in_tmp[24], out_tmp[40];
        memcpy(in_tmp, src, in_sz);
        memcpy(out_tmp, dst, out_sz);
        regs[0] = ((uint32_t (*)(void *, const void *))fn)(out_tmp, in_tmp);
        memcpy(dst, out_tmp, out_sz);
        break;
    }
    case A32_ACC_LOAD_TOK: {
        uint32_t *out_n = regs[0] ? map_guest(bindings, regs[0], 4, 4, 1) : NULL;
        if (regs[0] && !out_n) return -1;
        uint64_t tmp_n = 0;
        regs[0] = ((uint32_t (*)(uint64_t *, char *, uint64_t, const void *))fn)(&tmp_n, NULL, 0, NULL);
        if (out_n) *out_n = tmp_n > UINT32_MAX ? UINT32_MAX : (uint32_t)tmp_n;
        break;
    }
    case A32_ACC_NA_GET_STR: {
        uint32_t *out_n = regs[1] ? map_guest(bindings, regs[1], 4, 4, 1) : NULL;
        if (regs[1] && !out_n) return -1;
        uint64_t tmp_n = 0;
        regs[0] = ((uint32_t (*)(void *, uint64_t *, char *, uint64_t))fn)(NULL, &tmp_n, NULL, 0);
        if (out_n) *out_n = tmp_n > UINT32_MAX ? UINT32_MAX : (uint32_t)tmp_n;
        break;
    }
    case A32_ACC_LOAD_IMAGE: {
        uint32_t *out_n = regs[0] ? map_guest(bindings, regs[0], 4, 4, 1) : NULL;
        void *buf = (regs[1] && regs[2]) ? map_guest(bindings, regs[1], regs[2], 1, 1) : NULL;
        const void *uid_src = regs[3] ? map_guest(bindings, regs[3], 16, 4, 0) : NULL;
        if ((regs[0] && !out_n) || (regs[1] && regs[2] && !buf) || (regs[3] && !uid_src)) return -1;
        _Alignas(8) uint8_t uid_tmp[16] = {0};
        if (uid_src) memcpy(uid_tmp, uid_src, sizeof uid_tmp);
        uint64_t tmp_n = 0;
        regs[0] = ((uint32_t (*)(uint64_t *, void *, uint64_t, const void *))fn)(
            &tmp_n, buf, (uint64_t)regs[2], uid_src ? uid_tmp : NULL);
        if (out_n) *out_n = tmp_n > UINT32_MAX ? UINT32_MAX : (uint32_t)tmp_n;
        break;
    }
    case A32_ACC_AC_HAS_DONE: {
        uint8_t *done = map_guest(bindings, regs[1], 1, 1, 1);
        if (!done) return -1;
        regs[0] = ((uint32_t (*)(void *, uint8_t *))fn)(NULL, done);
        break;
    }
    case A32_ACC_AC_MOVE:
        (void)((void *(*)(void *, void *))fn)(NULL, NULL);
        break;
    case A32_SYS_EVENT_R0_UNSIG:
        if (!map_guest(bindings, regs[0], 8, 4, 1)) return -1;
        return A32_CALL_SYS_EV_UNSIG;
    case A32_SYS_EVENT_R1_SIG:
        if (!map_guest(bindings, regs[1], 8, 4, 1)) return -1;
        return A32_CALL_SYS_EV_SIG;
    case A32_AOC_LIST: {
        int32_t n = (int32_t)regs[2];
        if (n < 0 || n > 2048) return -1;
        int *out = n ? map_guest(bindings, regs[0], (uint32_t)n * 4u, 4, 1) : NULL;
        if (n && !out) return -1;
        regs[0] = (uint32_t)((int (*)(int *, int, int))fn)(out, (int32_t)regs[1], n);
        break;
    }
    case A32_SK_INIT4:
        regs[0] = ((uint32_t (*)(void *, uint64_t, uint64_t, int))fn)(
            NULL, (uint64_t)regs[1], (uint64_t)regs[2], (int32_t)regs[3]);
        break;
    case A32_NIFM_IP_CFG: {
        const uint32_t *sp0 = map_guest(bindings, regs[13], 4, 4, 0);
        if (!sp0) return -1;
        uint32_t addrs[5] = {regs[0], regs[1], regs[2], regs[3], *sp0};
        uint32_t *ptrs[5] = {0};
        for (unsigned k = 0; k < 5; ++k) {
            if (!addrs[k]) continue;
            ptrs[k] = map_guest(bindings, addrs[k], 4, 4, 1);
            if (!ptrs[k]) return -1;
        }
        regs[0] = ((uint32_t (*)(uint32_t *, uint32_t *, uint32_t *, uint32_t *, uint32_t *))fn)(
            ptrs[0], ptrs[1], ptrs[2], ptrs[3], ptrs[4]);
        break;
    }
    case A32_RES_IN16: {
        const void *src = map_guest(bindings, regs[0], 16, 4, 0);
        if (!src) return -1;
        _Alignas(8) uint8_t tmp[16];
        memcpy(tmp, src, sizeof tmp);
        regs[0] = ((uint32_t (*)(const void *))fn)(tmp);
        break;
    }
    case A32_RES_U64_IN16: {
        uint64_t a = (uint64_t)regs[0] | ((uint64_t)regs[1] << 32);
        const void *src = map_guest(bindings, regs[2], 16, 4, 0);
        if (!src) return -1;
        _Alignas(8) uint8_t tmp[16];
        memcpy(tmp, src, sizeof tmp);
        regs[0] = (uint32_t)((int (*)(uint64_t, const void *))fn)(a, tmp);
        break;
    }
    case A32_RES_OUT64_OUT64:
    case A32_RES_OUT64_OUT64_I32:
    case A32_RES_OUT64_OUT64_IN16: {
        void *d0 = regs[0] ? map_guest(bindings, regs[0], 8, 4, 1) : NULL;
        void *d1 = regs[1] ? map_guest(bindings, regs[1], 8, 4, 1) : NULL;
        if ((regs[0] && !d0) || (regs[1] && !d1)) return -1;
        int64_t v0 = 0, v1 = 0;
        if (table[i].abi == A32_RES_OUT64_OUT64) {
            regs[0] = ((uint32_t (*)(int64_t *, int64_t *))fn)(d0 ? &v0 : NULL, d1 ? &v1 : NULL);
        } else if (table[i].abi == A32_RES_OUT64_OUT64_I32) {
            regs[0] = ((uint32_t (*)(int64_t *, int64_t *, int))fn)(d0 ? &v0 : NULL, d1 ? &v1 : NULL, (int32_t)regs[2]);
        } else {
            const void *src = map_guest(bindings, regs[2], 16, 4, 0);
            if (!src) return -1;
            _Alignas(8) uint8_t uid[16];
            memcpy(uid, src, sizeof uid);
            regs[0] = ((uint32_t (*)(int64_t *, int64_t *, const void *))fn)(d0 ? &v0 : NULL, d1 ? &v1 : NULL, uid);
        }
        if (d0) memcpy(d0, &v0, sizeof v0);
        if (d1) memcpy(d1, &v1, sizeof v1);
        break;
    }
    case A32_RES_OUT32_OUT64: {
        int *d0 = regs[0] ? map_guest(bindings, regs[0], 4, 4, 1) : NULL;
        void *d1 = regs[1] ? map_guest(bindings, regs[1], 8, 4, 1) : NULL;
        if ((regs[0] && !d0) || (regs[1] && !d1)) return -1;
        int64_t v1 = 0;
        regs[0] = ((uint32_t (*)(int *, int64_t *))fn)(d0, d1 ? &v1 : NULL);
        if (d1) memcpy(d1, &v1, sizeof v1);
        break;
    }
    case A32_RES_IN16_I64_I64:
    case A32_RES_I32_I64_I64: {
        const void *sp = map_guest(bindings, regs[13], 8, 4, 0);
        if (!sp) return -1;
        int64_t s1 = (int64_t)((uint64_t)regs[2] | ((uint64_t)regs[3] << 32));
        int64_t s2 = 0;
        memcpy(&s2, sp, sizeof s2);
        if (table[i].abi == A32_RES_IN16_I64_I64) {
            const void *src = map_guest(bindings, regs[0], 16, 4, 0);
            if (!src) return -1;
            _Alignas(8) uint8_t uid[16];
            memcpy(uid, src, sizeof uid);
            regs[0] = ((uint32_t (*)(const void *, int64_t, int64_t))fn)(uid, s1, s2);
        } else {
            regs[0] = ((uint32_t (*)(int, int64_t, int64_t))fn)((int32_t)regs[0], s1, s2);
        }
        break;
    }
    case A32_RES_I64_I64: {
        int64_t s1 = (int64_t)((uint64_t)regs[0] | ((uint64_t)regs[1] << 32));
        int64_t s2 = (int64_t)((uint64_t)regs[2] | ((uint64_t)regs[3] << 32));
        regs[0] = ((uint32_t (*)(int64_t, int64_t))fn)(s1, s2);
        break;
    }
    case A32_RES_OUT1_STR: {
        uint8_t *out = map_guest(bindings, regs[0], 1, 1, 1);
        if (!out) return -1;
        regs[0] = ((uint32_t (*)(uint8_t *, const char *))fn)(out, NULL);
        break;
    }
    }
    return 1;
}
