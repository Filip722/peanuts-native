// PN's optional AArch32 pack consumer. The standard ARM64 loader never calls it.
#include "runtime.h"
#include "loader_internal.h"
#include "../../peanuts/import/nx_crypto.h"
#define DM_ARM32_IMPL
#include "arm32.h"
#include <fcntl.h>
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    BLOCK = 16384, PACK_MAX = 384 << 20, MODULES = 12, STACK = 1 << 20,
    HEADER = 68, PREFIX = HEADER + 32, RECORD = 60
};
#define WINDOW (1ull << 32)
_Static_assert(sizeof(void *) == 8 && offsetof(arm32_mod_desc_t, tr_off) == 16, "dispatch ABI");

typedef struct {
    NxArm32Module info;
    arm32_mod_desc_t desc;
    char name[16];
    uint8_t *mapping;
    size_t length;
} Bank;

struct NxArm32 {
    Bank banks[MODULES];
    size_t count;
    uint8_t *window;
    arm32_mod_desc_t *directory[65536];
    NxArm32Mode mode;
    NxArm32Service service;
    void *user;
    jmp_buf escape;
    const char *trap;
    arm32_ctx_t cpu;
};

typedef struct {
    A32Input input[MODULES];
    const uint8_t *index[MODULES], *code[MODULES], *meta;
    uint32_t meta_size;
} Package;

typedef struct {
    const uint8_t *p;
    size_t left;
} Cursor;

static const uint8_t *take(Cursor *c, size_t n) {
    if (n > c->left) return NULL;
    const uint8_t *p = c->p;
    c->p += n;
    c->left -= n;
    return p;
}

static void add_digest(NxSha256 *key, const uint8_t *p, size_t n) {
    uint8_t hash[32];
    nx_sha256(p, n, hash);
    nx_sha256_update(key, hash, sizeof hash);
}

// Parse bytes explicitly. Neither the NPDM nor the v1 index must be host-aligned.
static const char *parse(NxArm32 *h, Package *pkg, const NxArm32Pin *pin, const uint8_t *p, size_t n) {
    uint8_t digest[32];
    nx_sha256(p, n, digest);
    if (memcmp(digest, pin->digest, 32)) return "untrusted ARM32 package";
    nx_sha256(p, n - 32, digest);
    if (memcmp(digest, p + n - 32, 32)) return "bad ARM32 checksum";
    if (memcmp(p, "PNA32PK\0", 8) || rd(p + 8) != 1 || rd(p + 12) != 1 ||
        rd(p + 20) != pin->version || rd(p + 24) != (uint32_t)pin->title ||
        rd(p + 28) != pin->title >> 32 || memcmp(p + 36, pin->revision, 32))
        return "wrong ARM32 format, ABI, revision or title";
    h->count = rd(p + 16);
    if (h->count < 2 || h->count > MODULES) return "bad ARM32 module count";
    Cursor c = {p + PREFIX, n - PREFIX - 32};
    pkg->meta_size = rd(p + 32);
    const uint8_t *meta = pkg->meta = take(&c, pkg->meta_size);
    if (!meta || pkg->meta_size < 128 || pkg->meta_size > (1u << 20)) return "bad NPDM size";
    uint32_t aci = rd(meta + 112), length = rd(meta + 116);
    if (aci < 128 || length < 24 || !fits(pkg->meta_size, aci, length) ||
        memcmp(meta + aci, "ACI0", 4) || memcmp(meta + aci + 16, p + 24, 8))
        return "bad NPDM identity";

    NxSha256 key;
    nx_sha256_init(&key);
    nx_sha256_update(&key, p, HEADER);
    add_digest(&key, meta, pkg->meta_size);
    uint32_t base = ARM32_MOD_START, budget = MAX_TOTAL;
    int previous = '0' - 1;
    for (size_t i = 0; i < h->count; ++i) {
        Bank *b = &h->banks[i];
        const uint8_t *r = take(&c, RECORD);
        if (!r) return "short ARM32 descriptor";
        if (!i) strcpy(b->name, "main");
        else if (i + 1 == h->count) strcpy(b->name, "sdk");
        else {
            if (r[6] <= previous || r[6] > '9') return "bad subsdk order";
            previous = r[6];
            strcpy(b->name, "subsdk0");
            b->name[6] = (char)previous;
        }
        if (memcmp(r, b->name, 16)) return "bad ARM32 module name";
        uint32_t raw = rd(r + 32), size = rd(r + 40), text = rd(r + 44), code = rd(r + 48);
        if (raw < 256 || raw > (128u << 20) || rd(r + 36) != base || !size || size % BLOCK ||
            size > ARM32_MOD_END - base || !text || text % 4 || text > size || !code ||
            code % BLOCK || code > (128u << 20) || 16ull + text + code > budget ||
            (uint64_t)rd(r + 52) + rd(r + 56) != text / 4)
            return "bad ARM32 module layout";
        budget -= 16 + text + code;
        const uint8_t *file = take(&c, raw);
        if (!file || memcmp(r + 16, file + 64, 16) || rd(file + 24) != text)
            return "ARM32 module mismatch";
        nx_sha256_update(&key, r, 48);
        nx_sha256_update(&key, (uint8_t[12]){0}, 12);
        add_digest(&key, file, raw);
        pkg->input[i] = (A32Input){file, raw, base};
        pkg->index[i] = take(&c, text + 16);
        if (!a32_index_valid(pkg->index[i], text + 16, text, code)) return "bad ARM32 index";
        size_t padding = (BLOCK - (size_t)(c.p - p) % BLOCK) % BLOCK;
        const uint8_t *pad = take(&c, padding);
        if (!pad) return "short ARM32 padding";
        for (size_t j = 0; j < padding; ++j)
            if (pad[j]) return "nonzero ARM32 padding";
        pkg->code[i] = take(&c, code);
        if (!pkg->code[i]) return "short ARM32 code";
        b->info = (NxArm32Module){base, size, text, code, rd(r + 56), b->name, NULL};
        base += (size + 65535u) & ~65535u;
    }
    nx_sha256_final(&key, digest);
    if (c.left || memcmp(digest, p + HEADER, 32)) return "bad ARM32 cache key or trailing bytes";
    return NULL;
}

static const char *map_bank(NxArm32 *h, const Package *pkg, const Module *m, size_t i, size_t page) {
    Bank *b = &h->banks[i];
    NxArm32Module *a = &b->info;
    if (m->size != a->image_bytes) return "linked ARM32 image size mismatch";
    uint8_t *dst = h->window + a->base;
    if (mprotect(dst, m->size, PROT_READ | PROT_WRITE)) return "cannot populate guest image";
    memcpy(dst, m->data, m->size);
    a->image = dst;
    // Never make a read-only segment writable to accommodate a larger host page.
    size_t ro = m->size;
    if (h->mode == NX_A32_EXECUTE) {
        ro = m->seg[2].va & ~(page - 1);
        if (ro < m->seg[1].va + m->seg[1].bytes) return "writable segment shares a read-only page";
    }
    if (mprotect(dst, ro, PROT_READ)) return "cannot protect guest image";

    // The pinned encoder locates its module base exactly 16 KiB before translated code.
    size_t prefix = ((a->text_bytes + BLOCK - 1) & ~(BLOCK - 1)) + BLOCK;
    b->length = prefix + a->code_bytes;
    uint8_t *data = mmap(NULL, b->length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (data == MAP_FAILED) return "cannot allocate translation";
    b->mapping = data;
    uint8_t *code = data + prefix;
    memcpy(data, pkg->index[i] + 16, a->text_bytes);
    memcpy(code - BLOCK, &a->base, 4);
    memcpy(code, pkg->code[i], a->code_bytes);
    if (mprotect(data, b->length, PROT_READ)) return "cannot seal translation";
    if (h->mode == NX_A32_EXECUTE) {
        __builtin___clear_cache((char *)code, (char *)code + a->code_bytes);
        if (mprotect(code, a->code_bytes, PROT_READ | PROT_EXEC)) return "cannot enable translated code";
    }
    b->desc = (arm32_mod_desc_t){a->base, a->text_bytes, code, (const uint32_t *)data, b->name, m->size, 0};
    for (uint32_t j = 0; j < a->text_bytes; j += 65536)
        h->directory[(a->base + j) >> 16] = &b->desc;
    return NULL;
}

void nxhost_arm32_close(NxArm32 *h) {
    if (!h) return;
    for (size_t i = 0; i < MODULES; ++i)
        if (h->banks[i].mapping) munmap(h->banks[i].mapping, h->banks[i].length);
    if (h->window) munmap(h->window, WINDOW);
    free(h);
}

const NxArm32Module *nxhost_arm32_module(const NxArm32 *h, size_t i) {
    return h && i < h->count ? &h->banks[i].info : NULL;
}

static const char *load(NxArm32 *h, const NxArm32Pin *pin, const uint8_t *data, size_t size) {
    Package pkg = {0};
    const char *err = parse(h, &pkg, pin, data, size);
    if (err) return err;
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    if (page != 4096 && page != BLOCK) return "unsupported ARM32 page size";
    A32Set *set = NULL;
    err = a32_load_nso(pkg.input, h->count, pkg.meta, pkg.meta_size, NULL, 0, &set);
    if (err) return err;
    void *window = mmap(NULL, WINDOW, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (window == MAP_FAILED) err = "cannot reserve ARM32 window";
    else h->window = window;
    for (size_t i = 0; !err && i < h->count; ++i)
        err = map_bank(h, &pkg, &set->modules[i], i, page);
    a32_free(set);
    if (!err && h->mode == NX_A32_EXECUTE &&
        (mprotect(h->window + ARM32_STACK_START + BLOCK, STACK, PROT_READ | PROT_WRITE) ||
         mprotect(h->window + ARM32_TLS_START, BLOCK, PROT_READ | PROT_WRITE)))
        err = "cannot allocate initial ARM32 stack or TLS";
    return err;
}

const char *nxhost_arm32_open(const char *path, const NxArm32Pin *pin, NxArm32Mode mode, NxArm32 **out) {
    if (!out) return "missing ARM32 output";
    *out = NULL;
    if (!path || !pin || (mode != NX_A32_INSPECT && mode != NX_A32_EXECUTE))
        return "invalid ARM32 request";
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return "cannot open ARM32 package";
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < PREFIX + 32 || st.st_size > PACK_MAX) {
        close(fd);
        return "invalid ARM32 package size or type";
    }
    // Take an immutable snapshot. Never execute a mapping of the input file.
    size_t n = (size_t)st.st_size, pos = 0;
    uint8_t *p = malloc(n);
    NxArm32 *h = calloc(1, sizeof *h);
    if (p && h) {
        while (pos < n) {
            ssize_t got = read(fd, p + pos, n - pos);
            if (got <= 0) break;
            pos += (size_t)got;
        }
        h->mode = mode;
    }
    close(fd);
    const char *err = pos == n ? load(h, pin, p, n) : "cannot read ARM32 package";
    free(p);
    if (err) nxhost_arm32_close(h);
    else *out = h;
    return err;
}

// The counter trampoline has no context argument. Bind only during arm32_enter.
static _Thread_local NxArm32 *active;

static _Noreturn void stop(const char *reason) {
    active->trap = reason;
    longjmp(active->escape, 1);
}

static void dispatch(NxArm32Event event, uint32_t id, arm32_ctx_t *c) {
    uint32_t args[4];
    memcpy(args, c->r, sizeof args);
    if (!active->service || !active->service(active->user, event, id, c->r[15], args))
        stop(event == NX_A32_SVC ? "unhandled ARM32 SVC" : "unhandled ARM32 HLE");
    memcpy(c->r, args, sizeof args);
}

void arm32_hle_dispatch(uint32_t slot, arm32_ctx_t *c) {
    if ((c->r[15] & 3) || slot >= ARM32_HLE_MAX_SLOTS) stop("bad ARM32 HLE address");
    dispatch(NX_A32_HLE, slot, c);
}

void arm32_svc_dispatch(uint32_t id, arm32_ctx_t *c) {
    dispatch(NX_A32_SVC, id, c);
}

void arm32_bad_target(arm32_ctx_t *c) {
    (void)c;
    stop("bad ARM32 branch target");
}

uint32_t arm32_fallback_insn(uint32_t pc, uint32_t op, arm32_ctx_t *c) {
    (void)pc;
    (void)op;
    (void)c;
    stop("unsupported ARM32 instruction");
}

uint64_t arm32_read_cntpct(void) {
    stop("ARM32 counter unavailable");
}

const char *nxhost_arm32_call(NxArm32 *h, uint32_t pc, const uint32_t args[4],
                               NxArm32Service service, void *user, uint32_t *result) {
    if (!h || !args || !result || h->mode != NX_A32_EXECUTE) return "ARM32 execution disabled";
    if (active) return "nested ARM32 entry";
    if (h->trap) return "discard trapped ARM32 instance";
    arm32_mod_desc_t *desc = h->directory[pc >> 16];
    if (!desc || pc % 4 || pc - desc->guest_base >= desc->text_size) return "bad ARM32 entry";
    h->cpu = (arm32_ctx_t){.guest_base = h->window, .mod_dir = h->directory,
                           .tls32 = ARM32_TLS_START,
                           .svc_tramp = (void *)arm32_svc_trampoline,
                           .hle_tramp = (void *)arm32_hle_trampoline,
                           .cntpct_tramp = (void *)arm32_cntpct_trampoline,
                           .fallback_tramp = (void *)arm32_fallback_trampoline};
    memcpy(h->cpu.r, args, 4 * sizeof(uint32_t));
    h->cpu.r[13] = ARM32_STACK_START + BLOCK + STACK;
    h->cpu.r[14] = ARM32_RETURN_SENTINEL;
    h->service = service;
    h->user = user;
    active = h;
    if (setjmp(h->escape) == 0) {
        arm32_enter(&h->cpu, pc);
        *result = h->cpu.r[0];
    }
    active = NULL;
    h->service = NULL;
    h->user = NULL;
    return h->trap;
}
