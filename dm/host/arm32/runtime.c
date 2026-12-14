// PN's optional AArch32 pack consumer. The standard ARM64 loader never calls it.
#include "launch.h"
#include "memory.h"
#include "../map_limit.h"
#include "loader_internal.h"
#include "../../peanuts/import/nx_crypto.h"
#define DM_ARM32_IMPL
#include "arm32.h"
#include <fcntl.h>
#include <pthread.h>
#include <setjmp.h>
#include <errno.h>
#include <sched.h>
#include <time.h>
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
    Segment readable[3];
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
    // Below the instance mutex. A closed handle can still have waiters.
    unsigned waiters;
    int closed, complete, cancel;
    uint64_t id;
    uint32_t handle, stack_top, stack_bytes, tls;
    A32Move *mapped_stack;
    uint8_t priority, core;
} GuestThread;

typedef struct {
    GuestThread thread;
    pthread_t native;
    enum { EMPTY, CREATED, STARTED, JOINED } state;
} Worker;

struct NxArm32 {
    Bank banks[MODULES];
    size_t count;
    uint8_t *window;
    arm32_mod_desc_t *directory[65536];
    NxArm32Mode mode;
    A32Memory memory;
    GuestThread main_thread;
    Worker workers[WORKERS];
    pthread_mutex_t lock;
    pthread_cond_t changed;
    uint32_t serial;
    int sync_ready, stopping;
    const char *failure;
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
    memcpy(b->readable, m->seg, sizeof b->readable);
    for (unsigned j = 0; j < 3; ++j)
        a32_mem_module(&h->memory, a->base + m->seg[j].va, m->seg[j].mem, j);
    h->memory.pool -= m->size;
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

static int shutdown_workers(NxArm32 *h);

static int init_sync(NxArm32 *h) {
    if (pthread_mutex_init(&h->lock, NULL)) return 0;
    pthread_condattr_t attr;
    int ok = 0;
    if (!pthread_condattr_init(&attr)) {
#ifdef __APPLE__
        ok = !pthread_cond_init(&h->changed, &attr);
#else
        ok = !pthread_condattr_setclock(&attr, CLOCK_MONOTONIC) &&
             !pthread_cond_init(&h->changed, &attr);
#endif
        pthread_condattr_destroy(&attr);
    }
    if (!ok) pthread_mutex_destroy(&h->lock);
    return ok;
}

void nxhost_arm32_close(NxArm32 *h) {
    if (!h) return;
    if (h->sync_ready) {
        if (!shutdown_workers(h)) return; // never unmap a live worker
        pthread_cond_destroy(&h->changed);
        pthread_mutex_destroy(&h->lock);
    }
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
    h->memory.window = h->window;
    h->memory.host_page = (uint32_t)page;
    h->memory.pool = DM_SWITCH_APP_POOL;
    for (size_t i = 0; !err && i < h->count; ++i)
        err = map_bank(h, &pkg, &set->modules[i], i, page);
    a32_free(set);
    if (!err && h->mode == NX_A32_EXECUTE) {
        if (!init_sync(h)) return "cannot initialize ARM32 synchronization";
        h->sync_ready = 1;
        // Match hle_thread.c's first guest handle and ID in each private namespace.
        GuestThread *t = &h->main_thread;
        t->host = h;
        t->handle = 0x1001;
        t->id = 0x51;
        t->priority = pkg.meta[0xe];
        t->core = pkg.meta[0xf];
        t->stack_top = ARM32_STACK_START + BLOCK + STACK;
        t->tls = ARM32_TLS_START;
        t->stack_bytes = STACK;
        a32_mem_thread(&h->memory, t->stack_top, STACK, t->tls, 1);
        if (mprotect(h->window + t->stack_top - STACK, STACK, PROT_READ | PROT_WRITE) ||
            mprotect(h->window + t->tls, BLOCK, PROT_READ | PROT_WRITE))
            err = "cannot allocate initial ARM32 stack or TLS";
    }
    return err;
}

// Consume the descriptor on every path. Hash, parse and execute one private snapshot.
static const char *open_fd(int fd, const NxArm32Pin *pin, NxArm32Mode mode, NxArm32 **out) {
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

const char *nxhost_arm32_open(const char *path, const NxArm32Pin *pin, NxArm32Mode mode, NxArm32 **out) {
    if (!out) return "missing ARM32 output";
    *out = NULL;
    if (!path || !pin || (mode != NX_A32_INSPECT && mode != NX_A32_EXECUTE))
        return "invalid ARM32 request";
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return "cannot open ARM32 package";
    return open_fd(fd, pin, mode, out);
}

const char *a32_open_package(const char *dir, const NxArm32Pin *pin, NxArm32 **out) {
    if (!out) return "missing ARM32 output";
    *out = NULL;
    if (!dir || !pin) return "missing ARM32 launch identity";
    int root = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (root < 0) return "cannot open ARM32 package directory";
    struct stat manifest;
    if (fstatat(root, "pack.tsv", &manifest, AT_SYMLINK_NOFOLLOW) == 0 || errno != ENOENT) {
        close(root);
        return "mixed or unreadable ARM32 and ARM64 package directory";
    }
    int fd = openat(root, "arm32.pack", O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    close(root);
    if (fd < 0) return "cannot open ARM32 launch package";
    return open_fd(fd, pin, NX_A32_EXECUTE, out);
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
    BAD_CORE = 0xe201, BAD_HANDLE = 0xe401, BAD_POINTER = 0xe601,
    TIMED_OUT = 0xea01, CANCELLED = 0xec01, OUT_OF_RANGE = 0xee01, BAD_STATE = 0xfa01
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

// The instance lock protects handle visibility, completion, wait references
// and cancellation. Only the main guest may create, start or reap workers.
static GuestThread *lookup(uint32_t handle) {
    NxArm32 *h = active->host;
    if (handle == 0xffff8000u) return active;
    if (handle == h->main_thread.handle && !h->main_thread.closed) return &h->main_thread;
    for (unsigned i = 0; i < WORKERS; ++i) {
        Worker *w = &h->workers[i];
        if (w->state != EMPTY && !w->thread.closed && w->thread.handle == handle)
            return &w->thread;
    }
    return NULL;
}

static void fail_locked(NxArm32 *h, const char *reason) {
    if (!h->failure) h->failure = reason;
    pthread_cond_broadcast(&h->changed);
}

// Closed objects remain live until their final waiter drops its reference.
// A worker publishes complete as its last operation under the lock.
static int reclaim(NxArm32 *h) {
    for (unsigned i = 0; i < WORKERS; ++i) {
        Worker *w = &h->workers[i];
        GuestThread *t = &w->thread;
        if (w->state == EMPTY || !t->closed || t->waiters) continue;
        if (w->state == STARTED) {
            if (!t->complete) continue;
            if (pthread_join(w->native, NULL)) return 0;
            w->state = JOINED;
        }
        if (t->mapped_stack) {
            t->mapped_stack->in_use = 0;
        } else {
            uint8_t *base = h->window + (t->stack_top - STACK);
            memset(base, 0, STACK);
            if (mprotect(base, STACK, PROT_NONE)) return 0;
        }
        memset(h->window + t->tls, 0, BLOCK);
        if (mprotect(h->window + t->tls, BLOCK, PROT_NONE)) return 0;
        a32_mem_thread(&h->memory, t->stack_top, t->mapped_stack ? 0 : STACK, t->tls, 0);
        *w = (Worker){0};
    }
    return 1;
}

// Protect the full extent and one guard block on either side of a live stack.
static int touches_stack(const NxArm32 *h, uint32_t addr, uint32_t bytes) {
    for (unsigned i = 0; i <= WORKERS; ++i) {
        if (i && h->workers[i - 1].state == EMPTY) continue;
        const GuestThread *t = i ? &h->workers[i - 1].thread : &h->main_thread;
        if (overlaps(addr, bytes, t->stack_top - t->stack_bytes - BLOCK,
                     t->stack_bytes + 2*BLOCK)) return 1;
    }
    return 0;
}

static uint32_t create_worker(NxArm32 *h, const uint32_t *r, uint32_t *out) {
    // A32 puts priority in r0, entry/argument/SP in r1-r3 and processor in r4.
    if (active != &h->main_thread) return BAD_STATE;
    uint32_t core = r[4] == (uint32_t)-2 ? h->main_thread.core : r[4];
    if (core > 3) return BAD_CORE;
    if (r[0] > 63) return BAD_PRIORITY;
    if (!valid_entry(h, r[1])) return BAD_ADDRESS;
    if (!reclaim(h)) {
        fail_locked(h, "cannot reclaim ARM32 worker");
        return NO_RESOURCES;
    }
    unsigned n = 0;
    while (n < WORKERS && h->workers[n].state != EMPTY) ++n;
    if (n == WORKERS || h->serial >= 0x3ffffffeu - h->main_thread.handle) return NO_RESOURCES;

    uint32_t top = r[3];
    A32Move *mapped = a32_mem_stack(&h->memory, top);
    uint32_t bytes = mapped ? mapped->size : STACK;
    if (top > ARM32_STACK_START + ARM32_STACK_SIZE ||
        top < ARM32_STACK_START + bytes + BLOCK || bytes < BLOCK ||
        (!mapped && top % BLOCK) || (mapped && mapped->in_use) ||
        touches_stack(h, top - bytes, bytes) ||
        !a32_mem_free(&h->memory, top - bytes - BLOCK, BLOCK) ||
        !a32_mem_free(&h->memory, top, BLOCK) ||
        (!mapped && !a32_mem_free(&h->memory, top - bytes, bytes))) return BAD_ADDRESS;
    uint32_t tls = ARM32_TLS_START + (n + 1) * BLOCK;
    _Static_assert((WORKERS + 1) * BLOCK <= ARM32_TLS_SIZE, "worker TLS pool");
    uint8_t *base = h->window + (top - bytes);
    if (!mapped && mprotect(base, STACK, PROT_READ | PROT_WRITE)) return NO_RESOURCES;
    if (mprotect(h->window + tls, BLOCK, PROT_READ | PROT_WRITE)) {
        if (!mapped && mprotect(base, STACK, PROT_NONE)) fail_locked(h, "cannot restore ARM32 stack guard");
        return NO_RESOURCES;
    }
    GuestThread *t = &h->workers[n].thread;
    t->host = h;
    t->entry = r[1];
    t->argument = r[2];
    t->priority = (uint8_t)r[0];
    t->core = (uint8_t)core;
    t->stack_top = top;
    t->mapped_stack = mapped;
    t->stack_bytes = bytes;
    if (mapped) mapped->in_use = 1;
    a32_mem_thread(&h->memory, top, mapped ? 0 : STACK, tls, 1);
    t->tls = tls;
    ++h->serial;
    t->id = h->main_thread.id + h->serial;
    t->handle = h->main_thread.handle + h->serial;
    *out = t->handle;
    h->workers[n].state = CREATED;
    return 0;
}

static void *run_worker(void *arg) {
    GuestThread *t = arg;
    uint32_t args[4] = {t->argument, 0, 0, 0};
    enter_thread(t, t->entry, args);
    NxArm32 *h = t->host;
    pthread_mutex_lock(&h->lock);
    if (!t->exited && !t->trap) t->trap = "ARM32 worker returned without ExitThread";
    if (t->trap) fail_locked(h, t->trap);
    t->complete = 1;
    pthread_cond_broadcast(&h->changed);
    pthread_mutex_unlock(&h->lock);
    return NULL;
}

static uint32_t start_worker(NxArm32 *h, uint32_t handle) {
    if (active != &h->main_thread) return BAD_STATE;
    GuestThread *t = lookup(handle);
    if (!t) return BAD_HANDLE;
    if (t == &h->main_thread) return BAD_STATE;
    Worker *w = (Worker *)t; // thread is the first member of Worker
    if (w->state != CREATED) return BAD_STATE;
    if (pthread_create(&w->native, NULL, run_worker, t)) return NO_RESOURCES;
    w->state = STARTED;
    return 0;
}

// Terminal paths must wake both infinite waits and long sleeps. Never
// hold the mutex while joining a worker which may still have to exit.
static int shutdown_workers(NxArm32 *h) {
    pthread_mutex_lock(&h->lock);
    h->stopping = 1;
    pthread_cond_broadcast(&h->changed);
    pthread_mutex_unlock(&h->lock);
    int ok = 1;
    for (unsigned i = 0; i < WORKERS; ++i) {
        Worker *w = &h->workers[i];
        if (w->state != STARTED) continue;
        if (pthread_join(w->native, NULL)) { ok = 0; continue; }
        pthread_mutex_lock(&h->lock);
        w->state = JOINED;
        pthread_mutex_unlock(&h->lock);
    }
    return ok;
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

// Check the complete guest span before copying handles. Do not treat
// inaccessible holes or page padding as part of a module.
static int contains(uint32_t base, uint32_t size, uint32_t addr, uint32_t bytes) {
    return addr >= base && fits(size, addr - base, bytes);
}

static int guest_span(NxArm32 *h, uint32_t addr, uint32_t bytes, int write) {
    if (!bytes || (addr & 3) || bytes - 1 > UINT32_MAX - addr) return 0;
    if (contains(active->stack_top - active->stack_bytes, active->stack_bytes, addr, bytes) ||
        contains(active->tls, BLOCK, addr, bytes)) return 1;
    for (size_t i = 0; i < h->count; ++i) {
        const Bank *b = &h->banks[i];
        for (size_t j = 0; j < 3; ++j) {
            const Segment *s = &b->readable[j];
            if ((s->flags & (write ? W : R)) && contains(b->info.base + s->va, s->mem, addr, bytes))
                return 1;
        }
    }
    return a32_mem_access(&h->memory, addr, bytes, write);
}

static uint32_t memory_service(NxArm32 *h, uint32_t id, uint32_t *r) {
    if (id == 6) {
        r[1] = 0; // PageInfo
        if (!guest_span(h, r[0], 40, 1)) return BAD_POINTER;
        a32_mem_query(&h->memory, r[2], h->window + r[0]);
        return 0;
    }
    // Translated loads/stores execute outside the service lock. Do not
    // revoke any page while a second guest might be accessing it.
    if (active != &h->main_thread) return BAD_STATE;
    for (unsigned i = 0; i < WORKERS; ++i) {
        Worker *w = &h->workers[i];
        if (w->state == STARTED && !w->thread.complete) return BAD_STATE;
    }
    if ((id == 4 || id == 5) && !reclaim(h)) {
        fail_locked(h, "cannot release ARM32 worker memory");
        return NO_RESOURCES;
    }
    if (id == 4 && touches_stack(h, r[0], r[2])) return 0xd401;
    uint32_t status = a32_mem_change(&h->memory, id, r);
    if (h->memory.failed) fail_locked(h, "ARM32 memory protection failure");
    return status;
}

static uint64_t monotonic_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

// Recheck the original deadline after every wake, including spurious ones.
// Bound each platform timeout so large 64-bit guest durations cannot wrap.
static int wait_changed(NxArm32 *h, uint64_t start, int64_t ns) {
    if (ns < 0) return pthread_cond_wait(&h->changed, &h->lock);
    uint64_t elapsed = monotonic_ns() - start;
    if (elapsed >= (uint64_t)ns) return ETIMEDOUT;
    uint64_t next = (uint64_t)ns - elapsed;
    if (next > 60000000000ull) next = 60000000000ull;
#ifdef __APPLE__
    struct timespec relative = {(time_t)(next / 1000000000), (long)(next % 1000000000)};
    int rc = pthread_cond_timedwait_relative_np(&h->changed, &h->lock, &relative);
#else
    next += start + elapsed;
    struct timespec until = {(time_t)(next / 1000000000), (long)(next % 1000000000)};
    int rc = pthread_cond_timedwait(&h->changed, &h->lock, &until);
#endif
    return rc == ETIMEDOUT ? 0 : rc;
}

// Locked on entry and return. Retain the resolved targets even if a guest
// closes a handle while the condition variable has released the mutex.
static uint32_t wait_threads(NxArm32 *h, uint32_t addr, uint32_t count, int64_t ns, uint32_t *index) {
    GuestThread *targets[64];
    if (count > 64) return OUT_OF_RANGE;
    if (count && !guest_span(h, addr, 4 * count, 0)) return BAD_POINTER;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t handle = rd(h->window + addr + 4*i);
        targets[i] = lookup(handle);
        if (!targets[i]) return BAD_HANDLE;
    }
    for (unsigned i = 0; i < count; ++i) ++targets[i]->waiters;
#ifdef NX_A32_SYNC_TEST
    // The standalone test can close a handle precisely after registration.
    extern void a32_test_wait_registered(uint32_t caller, uint32_t count);
    a32_test_wait_registered(active->handle, count);
#endif
    uint64_t start = monotonic_ns();
    uint32_t result = CANCELLED;
    while (!h->stopping && !h->failure) {
        if (active->cancel) { active->cancel = 0; break; }
        for (unsigned i = 0; i < count; ++i) {
            if (targets[i]->complete) {
                *index = i;
                result = 0;
                goto done;
            }
        }
        int rc = wait_changed(h, start, ns);
        if (rc == ETIMEDOUT) { result = TIMED_OUT; break; }
        if (rc) { fail_locked(h, "ARM32 synchronization failure"); break; }
    }
done:
    for (unsigned i = 0; i < count; ++i) --targets[i]->waiters;
    return result;
}

static int64_t duration_ns(uint32_t low, uint32_t high) {
    return (int64_t)(((uint64_t)high << 32) | low);
}

static void sleep_thread(NxArm32 *h, int64_t ns) {
    uint64_t start = monotonic_ns();
    while (!h->stopping && !h->failure) {
        int rc = wait_changed(h, start, ns);
        if (rc == ETIMEDOUT) break;
        if (rc) { fail_locked(h, "ARM32 sleep failure"); break; }
    }
}

static int thread_service(uint32_t id, uint32_t *r) {
    NxArm32 *h = active->host;
    if (id == 0x0a) {
        active->exited = 1;
        longjmp(active->escape, 1);
    }
    int handled = 1;
    int yield = 0;
    pthread_mutex_lock(&h->lock);
    switch (id) {
    case 0x01: case 0x02: case 0x04: case 0x05: case 0x06:
        r[0] = memory_service(h, id, r);
        break;
    case 0x08: {
        uint32_t handle = 0;
        r[0] = create_worker(h, r, &handle);
        r[1] = handle;
        break;
    }
    case 0x09:
        r[0] = start_worker(h, r[0]);
        break;
    case 0x0b: {
        int64_t ns = duration_ns(r[0], r[1]);
        if (ns > 0) sleep_thread(h, ns);
        else yield = 1;
        break;
    }
    case 0x16: {
        GuestThread *t = lookup(r[0]);
        if (t && r[0] != 0xffff8000u) {
            t->closed = 1;
            r[0] = 0;
        } else r[0] = BAD_HANDLE;
        break;
    }
    case 0x18: {
        uint32_t index = 0;
        r[0] = wait_threads(h, r[1], r[2], duration_ns(r[0], r[3]), &index);
        r[1] = index;
        break;
    }
    case 0x19: {
        GuestThread *t = lookup(r[0]);
        if (t) {
            t->cancel = 1;
            pthread_cond_broadcast(&h->changed);
        }
        r[0] = t ? 0 : BAD_HANDLE;
        break;
    }
    default:
        handled = thread_query(id, r);
        break;
    }
    int interrupted = (id == 0x18 || id == 0x0b) && (h->stopping || h->failure);
    int memory_failed = h->memory.failed;
    pthread_mutex_unlock(&h->lock);
    if (memory_failed) stop("ARM32 memory protection failure");
    // Do not jump out of a locked critical section or leave retained targets.
    if (interrupted) {
        active->exited = 1;
        longjmp(active->escape, 1);
    }
    if (yield) sched_yield();
    return handled;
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
    if (thread_service(id, c->r)) return;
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
    pthread_mutex_lock(&h->lock);
    t->trap = h->failure;
    pthread_mutex_unlock(&h->lock);
    if (!t->trap) {
        t->service = service;
        t->user = user;
        enter_thread(t, pc, args);
        t->service = NULL;
        t->user = NULL;
    }
    // Successful calls leave workers running. Observe asynchronous errors
    // at both boundaries, and drain the instance on all terminal paths.
    pthread_mutex_lock(&h->lock);
    if (!t->trap) t->trap = h->failure;
    pthread_mutex_unlock(&h->lock);
    if (t->trap || t->exited) {
        if (!shutdown_workers(h)) t->trap = "cannot join ARM32 worker";
        else if (!t->trap) t->trap = h->failure;
    }
    if (!t->trap) *result = t->exited ? 0 : t->cpu.r[0];
    return t->trap;
}

const char *a32_run_main(NxArm32 *h) {
    if (!h || h->mode != NX_A32_EXECUTE || !h->count) return "ARM32 execution disabled";
    const uint32_t args[] = {0, h->main_thread.handle, 0, 0};
    uint32_t result;
    const char *err = nxhost_arm32_call(h, h->banks[0].info.base, args, NULL, NULL, &result);
    if (err) return err;
    return h->main_thread.exited ? NULL : "ARM32 entry returned without ExitThread";
}
