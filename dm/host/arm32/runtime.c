// PN's optional AArch32 pack consumer. The standard ARM64 loader never calls it.
#include "runtime.h"
#include "loader_internal.h"
#include "../../peanuts/import/nx_crypto.h"
#define DM_ARM32_IMPL
#include "arm32.h"
#include <fcntl.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    BLOCK = 16384, PACK_MAX = 384 << 20, MODULES = 12, STACK = 1 << 20,
    WORKERS = 8, HEADER = 68, PREFIX = HEADER + 32, RECORD = 60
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

// Each host thread owns its CPU, callback binding and escape target. Only
// the caller manages pthread handles. No process-wide ARM64 scheduler state.
typedef struct {
    NxArm32 *host;
    arm32_ctx_t cpu;
    jmp_buf escape;
    const char *trap;
    NxArm32Service service;
    void *user;
    uint32_t entry, argument;
    int exited;
    uint64_t id;
    uint32_t handle, stack_top, tls;
    uint8_t priority, core;
} GuestThread;

typedef struct {
    GuestThread thread;
    pthread_t native;
    enum { CREATED, STARTED, JOINED } state;
} Worker;

struct NxArm32 {
    Bank banks[MODULES];
    size_t count;
    uint8_t *window;
    arm32_mod_desc_t *directory[65536];
    NxArm32Mode mode;
    GuestThread main_thread;
    Worker workers[WORKERS];
    _Atomic unsigned published; // slots never move or get reused before close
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
    // NPDM META main-thread priority and default CPU. Validate before
    // computing a core mask. Inspection needs no executable thread.
    if (h->mode == NX_A32_EXECUTE && (pkg.meta[0xe] > 63 || pkg.meta[0xf] > 3))
        return "invalid ARM32 main thread parameters";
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
    if (!err && h->mode == NX_A32_EXECUTE) {
        // Match hle_thread.c's first guest handle and ID in each private namespace.
        GuestThread *t = &h->main_thread;
        t->host = h;
        t->handle = 0x1001;
        t->id = 0x51;
        t->priority = pkg.meta[0xe];
        t->core = pkg.meta[0xf];
        t->stack_top = ARM32_STACK_START + BLOCK + STACK;
        t->tls = ARM32_TLS_START;
        if (mprotect(h->window + t->stack_top - STACK, STACK, PROT_READ | PROT_WRITE) ||
            mprotect(h->window + t->tls, BLOCK, PROT_READ | PROT_WRITE))
            err = "cannot allocate initial ARM32 stack or TLS";
    }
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
    if (h) atomic_init(&h->published, 0);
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

// Never longjmp across a pthread boundary.
static _Thread_local GuestThread *active;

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

extern uint64_t a32_system_tick(void);

enum {
    BAD_ADDRESS = 0xcc01, NO_RESOURCES = 0xce01, BAD_PRIORITY = 0xe001,
    BAD_CORE = 0xe201, BAD_HANDLE = 0xe401, BAD_STATE = 0xfa01
};

static int valid_entry(const NxArm32 *h, uint32_t pc) {
    const arm32_mod_desc_t *desc = h->directory[pc >> 16];
    return desc && !(pc & 3) && pc - desc->guest_base < desc->text_size;
}

static void enter_thread(GuestThread *t, uint32_t pc, const uint32_t args[4]) {
    NxArm32 *h = t->host;
    arm32_ctx_t *cpu = &t->cpu;
    *cpu = (arm32_ctx_t){.guest_base = h->window, .mod_dir = h->directory,
                         .tls32 = t->tls,
                         .svc_tramp = (void *)arm32_svc_trampoline,
                         .hle_tramp = (void *)arm32_hle_trampoline,
                         .cntpct_tramp = (void *)arm32_cntpct_trampoline,
                         .fallback_tramp = (void *)arm32_fallback_trampoline};
    memcpy(cpu->r, args, 4 * sizeof(uint32_t));
    cpu->r[13] = t->stack_top;
    cpu->r[14] = ARM32_RETURN_SENTINEL;
    active = t;
    if (setjmp(t->escape) == 0) arm32_enter(cpu, pc);
    active = NULL;
}

static GuestThread *lookup(uint32_t handle) {
    NxArm32 *h = active->host;
    if (handle == 0xffff8000u) return active;
    if (handle == h->main_thread.handle) return &h->main_thread;
    unsigned index = handle - h->main_thread.handle - 1;
    // Acquire the immutable identity and scheduling fields published by CreateThread.
    return index < atomic_load(&h->published) ? &h->workers[index].thread : NULL;
}

static uint32_t create_worker(NxArm32 *h, const uint32_t *r, uint32_t *out) {
    // A32 puts priority in r0, entry/argument/SP in r1-r3 and processor in r4.
    if (active != &h->main_thread) return BAD_STATE;
    uint32_t core = r[4] == (uint32_t)-2 ? h->main_thread.core : r[4];
    if (core > 3) return BAD_CORE;
    if (r[0] > 63) return BAD_PRIORITY;
    if (!valid_entry(h, r[1])) return BAD_ADDRESS;
    unsigned n = atomic_load(&h->published);
    if (n == WORKERS) return NO_RESOURCES;

    // Until MapMemory exists, accept only private 1 MiB ranges in the
    // reserved stack region. Leave at least one inaccessible block between them.
    uint32_t top = r[3];
    if (top % BLOCK || top < h->main_thread.stack_top + STACK + BLOCK ||
        top > ARM32_STACK_START + ARM32_STACK_SIZE) return BAD_ADDRESS;
    for (unsigned i = 0; i < n; ++i) {
        uint32_t other = h->workers[i].thread.stack_top;
        if ((top > other ? top - other : other - top) < STACK + BLOCK) return BAD_ADDRESS;
    }
    uint32_t tls = ARM32_TLS_START + (n + 1) * BLOCK;
    _Static_assert((WORKERS + 1) * BLOCK <= ARM32_TLS_SIZE, "worker TLS pool");
    uint8_t *base = h->window + (top - STACK);
    if (mprotect(base, STACK, PROT_READ | PROT_WRITE)) return NO_RESOURCES;
    if (mprotect(h->window + tls, BLOCK, PROT_READ | PROT_WRITE)) {
        if (mprotect(base, STACK, PROT_NONE)) stop("cannot restore ARM32 stack guard");
        return NO_RESOURCES;
    }
    GuestThread *t = &h->workers[n].thread;
    t->host = h;
    t->entry = r[1];
    t->argument = r[2];
    t->priority = (uint8_t)r[0];
    t->core = (uint8_t)core;
    t->stack_top = top;
    t->tls = tls;
    t->id = h->main_thread.id + n + 1;
    t->handle = h->main_thread.handle + n + 1;
    *out = t->handle;
    atomic_store(&h->published, n + 1);
    return 0;
}

static void *run_worker(void *arg) {
    GuestThread *t = arg;
    uint32_t args[4] = {t->argument, 0, 0, 0};
    enter_thread(t, t->entry, args);
    if (!t->exited && !t->trap) t->trap = "ARM32 worker returned without ExitThread";
    return NULL;
}

static uint32_t start_worker(NxArm32 *h, uint32_t handle) {
    if (active != &h->main_thread) return BAD_STATE;
    GuestThread *t = lookup(handle);
    if (!t) return BAD_HANDLE;
    if (t == &h->main_thread) return BAD_STATE;
    Worker *w = &h->workers[t->handle - h->main_thread.handle - 1];
    if (w->state != CREATED) return BAD_STATE;
    if (pthread_create(&w->native, NULL, run_worker, t)) return NO_RESOURCES;
    w->state = STARTED;
    return 0;
}

static void join_workers(NxArm32 *h) {
    for (unsigned i = 0; i < h->published; ++i) {
        Worker *w = &h->workers[i];
        if (w->state != STARTED) continue;
        if (pthread_join(w->native, NULL)) {
            h->main_thread.trap = "cannot join ARM32 worker";
            continue;
        }
        w->state = JOINED;
        if (!h->main_thread.trap) h->main_thread.trap = w->thread.trap;
    }
}

// Horizon A32 outputs occupy individual 32-bit registers. A bad handle
// returns a kernel Result, which is recoverable without throwing a trap.
static int thread_query(uint32_t id, uint32_t *r) {
    if (id == 0x10) { // GetCurrentProcessorNumber returns the core directly.
        r[0] = active->core;
        return 1;
    }
    if (id != 0x0c && id != 0x0e && id != 0x25) return 0;
    uint32_t handle = r[id == 0x0e ? 2 : 1];
    const GuestThread *t = lookup(handle);
    r[0] = t ? 0 : BAD_HANDLE;
    if (id == 0x0c) { // GetThreadPriority
        r[1] = t ? t->priority : 0;
    } else if (id == 0x0e) { // GetThreadCoreMask, initially pinned to the ideal core
        r[1] = t ? t->core : 0;
        r[2] = t ? 1u << t->core : 0;
        r[3] = 0;
    } else { // GetThreadId
        r[1] = t ? (uint32_t)t->id : 0;
        r[2] = t ? (uint32_t)(t->id >> 32) : 0;
    }
    return 1;
}

void arm32_svc_dispatch(uint32_t id, arm32_ctx_t *c) {
    // GetSystemTick returns the counter itself in r0 (low) and r1 (high).
    // Avoid the ARM64 dispatcher's legacy Result and hook-pack conventions.
    if (id == 0x1e) {
        uint64_t ticks = a32_system_tick();
        c->r[0] = (uint32_t)ticks;
        c->r[1] = (uint32_t)(ticks >> 32);
        return;
    }
    if (id == 0x08) {
        uint32_t handle = 0;
        c->r[0] = create_worker(active->host, c->r, &handle);
        c->r[1] = handle;
        return;
    }
    if (id == 0x09) {
        c->r[0] = start_worker(active->host, c->r[0]);
        return;
    }
    if (id == 0x0a) {
        active->exited = 1;
        longjmp(active->escape, 1);
    }
    if (thread_query(id, c->r)) return;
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
    // CNTPCT and CNTVCT share the guest timebase with GetSystemTick.
    // The entry trampoline restores flags and splits this single sample.
    return a32_system_tick();
}

const char *nxhost_arm32_call(NxArm32 *h, uint32_t pc, const uint32_t args[4],
                               NxArm32Service service, void *user, uint32_t *result) {
    if (!h || !args || !result || h->mode != NX_A32_EXECUTE) return "ARM32 execution disabled";
    if (active) return "nested ARM32 entry";
    GuestThread *t = &h->main_thread;
    if (t->trap) return "discard trapped ARM32 instance";
    if (t->exited) return "ARM32 main thread exited";
    if (!valid_entry(h, pc)) return "bad ARM32 entry";
    t->service = service;
    t->user = user;
    enter_thread(t, pc, args);
    t->service = NULL;
    t->user = NULL;
    // Also join on a parent trap or ExitThread. The caller may read the
    // module views or close the address space immediately after this call.
    join_workers(h);
    if (!t->trap) *result = t->exited ? 0 : t->cpu.r[0];
    return t->trap;
}
