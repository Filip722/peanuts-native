// PN's optional AArch32 pack consumer. The standard ARM64 loader never calls it.
#include "launch.h"
#include "memory.h"
#ifdef NX_ARM32_PREPARED
#include "bridges.h"
#endif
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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    BLOCK = 16384, PACK_MAX = 384 << 20, MODULES = 12, STACK = 1 << 20,
    WORKERS = 8, GUEST_CORES = 0xf, HEADER = 68, PREFIX = HEADER + 32, RECORD = 60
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

typedef enum { NOT_WAITING, ON_MUTEX, ON_KEY, ON_ADDRESS } WaitKind;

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
    WaitKind waiting;
    uint32_t mutex, key, tag;
    uint64_t sequence;
    uint64_t id;
    uint32_t handle, stack_top, stack_bytes, tls;
    A32Move *mapped_stack;
    uint8_t priority, core, affinity;
} GuestThread;

typedef struct {
    GuestThread thread;
    pthread_t native;
    enum { EMPTY, CREATED, STARTED, JOINED } state;
} Worker;

// Match guest_main in ../main.c, using only addresses resolved in this
// linked module set. The dynamic tables are freed before the first call.
enum { LIBC0, OS_INIT, LIBC1, SDK_INIT, SET_ARGC, SET_ARGV, STARTUP, LIBC2, GAME_MAIN, STAGES };
static const char *const startup_names[STAGES] = {
    "_init_libc0", "nnosInitialize", "_init_libc1", "nninitInitializeSdkModule",
    "_ZN2nn2os11SetHostArgcEi", "_ZN2nn2os11SetHostArgvEPPc", "nninitStartup", "_init_libc2", "nnMain"
};

typedef struct {
    uint32_t stage[STAGES], init[MODULES];
    int direct, started;
    const char *error;
} Startup;

static const char *resolve_startup(Startup *plan, const A32Set *set) {
    size_t sdk = set->count - 1;
    uint32_t ignored;
    const Module *main = &set->modules[0];
    if (!a32_symbol(set, 0, "nnMain", &ignored) && !a32_symbol(set, sdk, "nnosInitialize", &ignored)) {
        // Standalone fixtures have an explicit A32 branch over MOD0. A
        // zero header word is not an entry point for a linked SDK title.
        uint32_t op = rd(main->data);
        int64_t target = 8 + 4 * ((int64_t)((op & 0xffffff) ^ 0x800000) - 0x800000);
        if ((op >> 24) != 0xea || target < rd(main->data + 4) + 28 ||
            target + 4 > main->seg[0].bytes) return "missing ARM32 startup exports";
        plan->direct = 1;
        return NULL;
    }
    for (unsigned i = 0; i < STAGES; ++i) {
        size_t index = i == STARTUP || i == GAME_MAIN ? 0 : sdk;
        if (!a32_entry(set, index, startup_names[i], &plan->stage[i]))
            return "missing or invalid ARM32 startup function";
    }
    for (size_t i = 0; i < set->count; ++i) {
        const Module *m = &set->modules[i];
        uint32_t off = m->tag[12]; // DT_INIT
        if (off) {
            if (!a32_text_entry(m, off)) return "invalid ARM32 module initializer";
            plan->init[i] = m->base + off;
        }
    }
    return NULL;
}

enum { SM_SLOTS = 8, SM_BASE = 0x30000000 };
typedef enum { SERVICE_MANAGER, LOG_SERVICE, LOGGER, FS_PROXY } SessionKind;
// Cloned sessions share one filesystem proxy and its domain object.
typedef struct {
    unsigned refs;
    int domain, initialized, released;
    uint32_t next_storage, storage[8];
} FsProxy;
typedef struct {
    uint32_t handle;
    SessionKind kind;
    int registered, closed;
    FsProxy *fs;
} SmSession;

enum { EVENTS = 32, TRANSFERS = 32, OBJECT_BASE = 0x38000000,
       OBJECT_LIMIT = 0x3ffffffe - OBJECT_BASE };
typedef struct { uint32_t handle, addr, bytes; } Transfer;
typedef struct {
    uint32_t writer, reader;
    unsigned waiters;
    int signaled;
    uint64_t generation;
    uint32_t vsync_addr;
    uint64_t next_tick;
} GuestEvent;

struct NxArm32 {
    uint32_t object_serial;
    Transfer transfer[TRANSFERS];
    GuestEvent events[EVENTS];
#ifdef NX_ARM32_PREPARED
    A32Bindings bindings;
    uint32_t create_system_event, event_writer;
    int creating_vsync;
#endif
    SmSession sm[SM_SLOTS];
    FsProxy proxies[SM_SLOTS];
    int romfs_fd;
    uint64_t romfs_bytes;
#ifdef NX_ARM32_PREPARED
    unsigned storage_reads;
#endif
    uint32_t sm_serial;
    Startup startup;
    Bank banks[MODULES];
    size_t count;
    uint8_t *window;
    arm32_mod_desc_t *directory[65536];
    NxArm32Mode mode;
    A32Memory memory;
    uint64_t title, entropy[4], info_seen;
    uint32_t sys_resource, entropy_mask, exception_page;
    GuestThread main_thread;
    Worker workers[WORKERS];
    pthread_mutex_t lock;
    pthread_cond_t changed;
    uint32_t serial;
    uint8_t default_core;
#ifdef NX_ARM32_PREPARED
    unsigned scheduling_seen;
#endif
    uint64_t sequence;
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
#ifdef NX_ARM32_PREPARED
        a32_close_pools(&h->bindings);
#endif
        pthread_cond_destroy(&h->changed);
        pthread_mutex_destroy(&h->lock);
    }
    for (size_t i = 0; i < MODULES; ++i)
        if (h->banks[i].mapping) munmap(h->banks[i].mapping, h->banks[i].length);
    if (h->romfs_bytes) close(h->romfs_fd);
    if (h->window) munmap(h->window, WINDOW);
    free(h);
}

const NxArm32Module *nxhost_arm32_module(const NxArm32 *h, size_t i) {
    return h && i < h->count ? &h->banks[i].info : NULL;
}

// Mirror thread.c with a guest address in the final word of the 32-bit
// thread-local region. The rest of the new or recycled TLS page is zero.
// Set this only at allocation. The SDK may replace it during execution.
static void init_thread_local(NxArm32 *h, uint32_t tls) {
    enum { TLR_SIZE = 0x200, THREAD_OBJECT_SIZE = 0x400 };
    _Static_assert(TLR_SIZE + THREAD_OBJECT_SIZE <= BLOCK, "thread object fits TLS page");
    uint32_t object = tls + TLR_SIZE;
    memcpy(h->window + tls + TLR_SIZE - sizeof object, &object, sizeof object);
}

#ifdef NX_ARM32_PREPARED
static void *map_graphics(uint32_t addr, uint32_t bytes, int write);
#endif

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
    h->title = pin->title;
    h->sys_resource = rd(pkg.meta + 0x14);
    h->memory.pool = DM_SWITCH_APP_POOL - STACK;
#ifdef NX_ARM32_PREPARED
    if (!err && h->mode == NX_A32_EXECUTE) {
        err = a32_bind_forced(&h->bindings, set, a32_find_host);
        h->bindings.map = map_graphics;
        // Use the linked guest SDK to construct its own SystemEventType.
        // These exports are optional until a title asks for display vsync.
        if (!err && set->count) {
            a32_entry(set, set->count - 1,
                      "_ZN2nn2os17CreateSystemEventEPNS0_15SystemEventTypeENS0_14EventClearModeEb",
                      &h->create_system_event);
            a32_entry(set, set->count - 1,
                      "_ZN2nn2os30GetWritableHandleOfSystemEventEPKNS0_15SystemEventTypeE",
                      &h->event_writer);
        }
        if (!err && h->bindings.count)
            fprintf(stderr, "[a32] %u PN host bindings, SDK major %u\n",
                    h->bindings.count, h->bindings.sdk_major);
    }
#endif
    for (size_t i = 0; !err && i < h->count; ++i)
        err = map_bank(h, &pkg, &set->modules[i], i, page);
    if (!err && h->mode == NX_A32_EXECUTE) h->startup.error = resolve_startup(&h->startup, set);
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
        h->default_core = pkg.meta[0xf];
        t->core = h->default_core;
        t->affinity = 1u << t->core;
        t->stack_top = ARM32_STACK_START + BLOCK + STACK;
        t->tls = ARM32_TLS_START;
        t->stack_bytes = STACK;
        a32_mem_thread(&h->memory, t->stack_top, STACK, t->tls, 1);
        if (mprotect(h->window + t->stack_top - STACK, STACK, PROT_READ | PROT_WRITE) ||
            mprotect(h->window + t->tls, BLOCK, PROT_READ | PROT_WRITE))
            err = "cannot allocate initial ARM32 stack or TLS";
        else init_thread_local(h, t->tls);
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

enum { ROMFS_PREFIX = 96, MAX_STORAGE_READ = 16 << 20 };

static uint64_t read_u64(const uint8_t *src) {
    return rd(src) | ((uint64_t)rd(src + 4) << 32);
}

static int read_exact(int fd, uint8_t *to, size_t n, uint64_t off) {
    while (n) {
        ssize_t got = pread(fd, to, n, (off_t)off);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return 0;
        off += (uint64_t)got;
        to += got;
        n -= (size_t)got;
    }
    return 1;
}

// The optional data image is private to the selected build. It cannot
// supply a code pin or a guest-selected path. Only its payload is visible.
static const char *open_romfs(NxArm32 *h, int root, const NxArm32Pin *pin) {
    int fd = openat(root, "arm32.romfs", O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return errno == ENOENT ? NULL : "cannot open private ARM32 RomFS";
    struct stat st;
    uint8_t hdr[ROMFS_PREFIX + 80];
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < (off_t)sizeof hdr ||
        !read_exact(fd, hdr, sizeof hdr, 0) || memcmp(hdr, "PNROMFS1", 8) ||
        read_u64(hdr + 8) != pin->title || rd(hdr + 16) != pin->version ||
        memcmp(hdr + 20, pin->revision, 32) || memcmp(hdr + 52, pin->digest, 32) ||
        rd(hdr + 84) || read_u64(hdr + 88) != (uint64_t)st.st_size - ROMFS_PREFIX ||
        read_u64(hdr + ROMFS_PREFIX) != 80) {
        close(fd);
        return "invalid or mismatched ARM32 RomFS";
    }
    h->romfs_fd = fd;
    h->romfs_bytes = read_u64(hdr + 88);
    return NULL;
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

// Only the app's private store has this layout. The packer's code slot
// stays dedicated to arm32.pack. The sibling directory is never a code source.
const char *a32_open_prepared(const char *dir, const NxArm32Pin *pin, NxArm32 **out) {
    const char *err = a32_open_package(dir, pin, out);
    if (err) return err;
    int root = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (root < 0) err = "cannot access private ARM32 slot";
    else {
        int data = openat(root, "../romfs", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (data >= 0) {
            err = open_romfs(*out, data, pin);
            close(data);
        } else if (errno != ENOENT) err = "cannot access private ARM32 data directory";
        close(root);
    }
    if (err) {
        nxhost_arm32_close(*out);
        *out = NULL;
    }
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

#ifdef NX_ARM32_PREPARED
static void bind_vsync(NxArm32 *h, arm32_ctx_t *c);
#endif

void arm32_hle_dispatch(uint32_t slot, arm32_ctx_t *c) {
    if ((c->r[15] & 3) || slot >= ARM32_HLE_MAX_SLOTS) stop("bad ARM32 HLE address");
#ifdef NX_ARM32_PREPARED
    NxArm32 *h = active->host;
    pthread_mutex_lock(&h->lock);
    int rc = a32_call_forced(&h->bindings, slot, c->r);
    pthread_mutex_unlock(&h->lock);
    if (rc == A32_CALL_VSYNC) { bind_vsync(h, c); return; }
    if (rc == -1) stop("invalid ARM32 graphics argument");
    if (rc < 0) stop("unsupported ARM32 graphics call");
    if (rc) return;
#endif
    dispatch(NX_A32_HLE, slot, c);
}

extern uint64_t a32_system_tick(void);
extern uint64_t a32_entropy64(void);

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
    uint32_t core = r[4] == (uint32_t)-2 ? h->default_core : r[4];
    if (core > 3) return BAD_CORE;
    if (r[0] > 63) return BAD_PRIORITY;
    if (!valid_entry(h, r[1])) return BAD_ADDRESS;
    if (!reclaim(h)) {
        fail_locked(h, "cannot reclaim ARM32 worker");
        return NO_RESOURCES;
    }
    unsigned n = 0;
    while (n < WORKERS && h->workers[n].state != EMPTY) ++n;
    if (n == WORKERS || h->serial >= SM_BASE - h->main_thread.handle) return NO_RESOURCES;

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
    t->affinity = 1u << t->core;
    t->stack_top = top;
    t->mapped_stack = mapped;
    t->stack_bytes = bytes;
    if (mapped) mapped->in_use = 1;
    a32_mem_thread(&h->memory, top, mapped ? 0 : STACK, tls, 1);
    t->tls = tls;
    init_thread_local(h, tls);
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

// Same register order as nxnative's A32 adapters. Under the instance
// mutex pick_waiter observes a new priority without losing FIFO order.
// Only guest scheduling state changes. Android pthread policy is untouched.
static uint32_t set_scheduling(NxArm32 *h, uint32_t id, const uint32_t *r) {
    GuestThread *t = lookup(r[0]);
    if (!t) return BAD_HANDLE;
    if (id == 0x0d) {
        if (r[1] > 63) return BAD_PRIORITY;
        t->priority = (uint8_t)r[1];
        return 0;
    }
    uint32_t core = r[1];
    uint64_t mask = r[2] | ((uint64_t)r[3] << 32);
    if (core == (uint32_t)-2) {
        core = h->default_core;
        mask = 1u << core;
    }
    if (!mask || (mask & ~(uint64_t)GUEST_CORES)) return BAD_CORE;
    if (core == (uint32_t)-1 || core == (uint32_t)-3) {
        // PN retains an eligible current core, else picks the lowest member.
        core = t->core;
        if (!(mask & (1u << core))) core = (uint32_t)__builtin_ctz((unsigned)mask);
    }
    if (core > 3 || !(mask & (1u << core))) return BAD_CORE;
    t->core = (uint8_t)core;
    t->affinity = (uint8_t)mask;
    return 0;
}

// Horizon A32 outputs occupy individual 32-bit registers.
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
        r[2] = t ? t->affinity : 0;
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

static int guest_bytes(NxArm32 *h, uint32_t addr, uint32_t bytes, int write) {
    if (!bytes || bytes - 1 > UINT32_MAX - addr) return 0;
    if (h->startup.started && !h->startup.direct && contains(ARM32_AUX_START, BLOCK, addr, bytes)) return 1;
    if (h->exception_page && contains(h->exception_page, BLOCK, addr, bytes)) return 1;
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

#ifdef NX_ARM32_PREPARED
static void *map_graphics(uint32_t addr, uint32_t bytes, int write) {
    NxArm32 *h = active->host;
    return guest_bytes(h, addr, bytes, write) ? h->window + addr : NULL;
}

int a32_active_sdk_major(void) {
    return active ? (int)active->host->bindings.sdk_major : -1;
}
#endif

static int guest_span(NxArm32 *h, uint32_t addr, uint32_t bytes, int write) {
    return !(addr & 3) && guest_bytes(h, addr, bytes, write);
}

// Sessions live in the same instance as the guest threads. All accesses
// are serialized by the service lock. A reused slot gets a new handle.
static SmSession *sm_session(NxArm32 *h, uint32_t handle) {
    if (handle <= SM_BASE) return NULL;
    for (unsigned i = 0; i < SM_SLOTS; ++i)
        if (h->sm[i].handle == handle) return &h->sm[i];
    return NULL;
}

static uint32_t new_session(NxArm32 *h, SessionKind kind, FsProxy *fs, uint32_t *out) {
    if (h->sm_serial >= OBJECT_BASE - SM_BASE) return NO_RESOURCES;
    for (unsigned n = 0; n < SM_SLOTS; ++n) {
        if (h->sm[n].handle) continue;
        if (kind == FS_PROXY && !fs) {
            for (unsigned i = 0; i < SM_SLOTS; ++i) {
                if (h->proxies[i].refs) continue;
                fs = &h->proxies[i];
                *fs = (FsProxy){0};
                break;
            }
            if (!fs) return NO_RESOURCES;
        }
        if (fs) ++fs->refs;
        *out = SM_BASE + ++h->sm_serial;
        h->sm[n] = (SmSession){.handle = *out, .kind = kind, .fs = fs};
        return 0;
    }
    return NO_RESOURCES;
}

static uint32_t connect_port(NxArm32 *h, uint32_t addr, uint32_t *out) {
    // Port names may be unaligned and can end at the last readable byte.
    // Copy once, stopping at NUL. Never pass guest memory to host strcmp.
    char name[12];
    for (unsigned i = 0; i < sizeof name; ++i) {
        if (i > UINT32_MAX - addr || !guest_bytes(h, addr + i, 1, 0)) return BAD_POINTER;
        name[i] = (char)h->window[addr + i];
        if (name[i]) continue;
        if (strcmp(name, "sm:")) return 0xf201; // NotFound
        return new_session(h, SERVICE_MANAGER, NULL, out);
    }
    return OUT_OF_RANGE;
}

#ifdef NX_ARM32_PREPARED
// Report only known public service names. Never print arbitrary guest bytes.
static const char *sm_target(const uint8_t *name) {
    static const char services[][9] = {
        "appletOE", "appletAE", "fsp-srv", "set", "set:sys", "hid", "time:u",
        "time:s", "acc:u0", "lm", "fatal:u", "nvdrv", "vi:u", "audren:u",
        "nifm:u", "pctl", "pm:info", "psc:m", "ldr:ro", "csrng", "spl:", "bcat:u",
        "vi:s", "vi:m", "dispdrv", "apm", "apm:p", "apm:sys", "acc:u1",
        "pl:u", "aoc:u", "audout:u", "nvdrv:a", "nvdrv:s", "caps:u", "pctl:a",
        "hid:sys", "time:a", "mm:u", "hwopus", "lbl", "nfc:user", "fsp-pr",
        "ns:am2", "sfdnsres", "ssl", "prepo:u", "nifm:a", "audctl", "auddev",
        "audin:u", "friend:u", "set:cal", "psm", "apm:am", "pctl:s", "mii:u"
    };
    for (size_t i = 0; i < sizeof services / sizeof *services; ++i)
        if (!memcmp(name, services[i], 8)) return services[i];
    return "unrecognized";
}
#endif

// A domain object is scoped to the proxy, including all its clones. A
// closed ID is never recycled during that proxy's lifetime.
static uint32_t *storage_slot(FsProxy *fs, uint32_t id) {
    for (size_t i = 0; i < sizeof fs->storage / sizeof fs->storage[0]; ++i)
        if (fs->storage[i] == id) return &fs->storage[i];
    return NULL;
}

// Accept one HIPC receive buffer and no other descriptors. Stage reads
// before committing to guest memory so short reads have no side effects.
static int storage_read(NxArm32 *h, const uint8_t *msg, const uint8_t *in) {
    uint32_t capacity = rd(msg + 8), addr = rd(msg + 12), flags = rd(msg + 16);
    uint64_t off = read_u64(in), n = read_u64(in + 8);
    if (flags > 1 || n > MAX_STORAGE_READ || n != capacity ||
        off > h->romfs_bytes || n > h->romfs_bytes - off) return 0;
    if (!n) return 1;
    if (!guest_bytes(h, addr, capacity, 1) ||
        (addr < active->tls + 0x100 && (uint64_t)addr + n > active->tls)) return 0;
    uint8_t *tmp = malloc(capacity);
    if (!tmp) return 0;
    int ok = read_exact(h->romfs_fd, tmp, capacity, ROMFS_PREFIX + off);
    if (ok) memcpy(h->window + addr, tmp, capacity);
    free(tmp);
#ifdef NX_ARM32_PREPARED
    if (ok && h->storage_reads++ < 4)
        fprintf(stderr, "[a32] IStorage Read ok (%u bytes)\n", capacity);
#endif
    return ok;
}

// Deliberately narrow HIPC support. Only the active thread's 0x100-byte
// message area is accessible. Unsupported requests retain all registers
// and guest bytes so the regular dispatch path can report the stop.
static int send_sm(NxArm32 *h, uint32_t *r) {
    SmSession *s = sm_session(h, r[0]);
    if (!s) { r[0] = BAD_HANDLE; return 1; }
    if (s->closed) { r[0] = 0xf601; return 1; }
#ifdef NX_ARM32_PREPARED
    const char *label = s->kind == SERVICE_MANAGER ? "sm" : s->kind == LOG_SERVICE ? "lm" :
                        s->kind == FS_PROXY ? "fsp-srv" : "ILogger";
#endif
    uint8_t *tls = h->window + active->tls;
    uint8_t msg[0x100];
    memcpy(msg, tls, sizeof msg);
    uint32_t type = rd(msg), meta = rd(msg + 4), words = meta & 0x3ff;
    if (type == 2 && !meta) {
        s->closed = 1; // HIPC Close. CloseHandle still releases the slot.
        r[0] = 0xf601;
        return 1;
    }
    int pid = (int)(meta >> 31);
    // A single B descriptor is legal only for a domain IStorage read.
    int receive = (type == 0x01000004 || type == 0x01000006) && !pid &&
                  s->fs && s->fs->domain && words == 16;
    if (receive) type &= 0xffff;
    unsigned raw = (pid || receive) ? 20 : 8, cm = (raw + 15u) & ~15u;
    // No other buffers, receive list, copied or moved handles. A special header
    // must contain exactly one PID descriptor. Ignore the guest PID value.
    if ((type != 4 && type != 6 && type != 5 && type != 7) ||
        (meta & 0x7ffffc00u) || (pid && rd(msg + 8) != 1) ||
        words < 8 || words > (sizeof msg - raw) / 4) {
#ifdef NX_ARM32_PREPARED
        fprintf(stderr, "[a32] %s unsupported HIPC type %u words %u pid %d\n",
                label, type & 0xffff, words, pid);
#endif
        return 0;
    }
    int control = type == 5 || type == 7;
    FsProxy *fs = s->fs;
    int domain = fs && fs->domain && !control;
    uint32_t *storage = NULL, returned = 0;
    if (domain) {
        uint32_t header = rd(msg + cm), object = rd(msg + cm + 4);
        if (object > 1) storage = storage_slot(fs, object);
        if (!storage && (object != 1 || fs->released || receive)) return 0;
        if (header == 2 && !pid && words == 8) {
            if (storage) *storage = 0;
            else fs->released = 1;
            memset(tls, 0, 8);
            r[0] = 0;
            return 1;
        }
        if (words < 12 || (header & 0xffff) != 1 || (header >> 16) != (words - 8) * 4)
            return 0;
        cm += 16;
        words -= 4;
    }
    if (rd(msg + cm) != 0x49434653 || rd(msg + cm + 4) > 1) return 0;
    uint32_t cmd = rd(msg + cm + 8), version = rd(msg + cm + 4);
    uint32_t reply[16] = {0, 8, 0, 0, 0x4f434653, version, 0, 0}; // SFCO
    // Special header and one moved handle add two words before the raw
    // data. The aligned CMIF header stays at byte 16 in both layouts.
    unsigned data = 8;
    static const uint8_t lm_name[8] = {'l', 'm'};
    int get = s->kind == SERVICE_MANAGER && s->registered && !control && cmd == 1 &&
              !pid && words == 10;
    int get_lm = get && !memcmp(msg + cm + 16, lm_name, sizeof lm_name);
    int get_fs = get && !memcmp(msg + cm + 16, "fsp-srv", 8);
    int clone_fs = fs && !fs->released && control && !pid &&
                   ((cmd == 2 && words == 8) || (cmd == 4 && words == 9));
    int open_logger = s->kind == LOG_SERVICE && !control && cmd == 0 && pid && words == 10;
    if (storage) {
        if (receive && !cmd) {
            if (!storage_read(h, msg, msg + cm + 16)) {
#ifdef NX_ARM32_PREPARED
                fprintf(stderr, "[a32] IStorage Read rejected\n");
#endif
                return 0;
            }
        } else if (!pid && !receive && cmd == 4 && words == 8) {
            reply[1] = 10;
            reply[8] = (uint32_t)h->romfs_bytes;
            reply[9] = (uint32_t)(h->romfs_bytes >> 32);
#ifdef NX_ARM32_PREPARED
            fprintf(stderr, "[a32] IStorage GetSize ok\n");
#endif
        } else {
#ifdef NX_ARM32_PREPARED
            fprintf(stderr, "[a32] IStorage unsupported command %u\n", cmd);
#endif
            return 0;
        }
    } else if (domain && fs->initialized && !pid && cmd == 200 && words == 8 && h->romfs_bytes) {
        uint32_t *slot = storage_slot(fs, 0);
        if (!slot || fs->next_storage >= UINT32_MAX - 1) {
            r[0] = NO_RESOURCES;
            return 1;
        }
        returned = *slot = 1 + ++fs->next_storage;
        reply[1] = 9;
        reply[8] = returned;
#ifdef NX_ARM32_PREPARED
        fprintf(stderr, "[a32] fsp-srv OpenDataStorageByCurrentProcess ok\n");
#endif
    } else if (get_lm || open_logger || get_fs || clone_fs) {
        SessionKind kind = get_lm ? LOG_SERVICE : open_logger ? LOGGER : FS_PROXY;
        uint32_t result = new_session(h, kind, fs, &reply[3]);
        if (result) { r[0] = result; return 1; }
        reply[1] |= 0x80000000u;
        reply[2] = 1u << 5; // move count 1, no copies or PID
        data = 16;
#ifdef NX_ARM32_PREPARED
        fprintf(stderr, "[a32] %s ok\n", get_fs ? "sm GetService fsp-srv" :
                clone_fs ? "fsp-srv clone" : get_lm ? "sm GetService lm" : "lm OpenLogger");
#endif
    } else if (fs && control && !pid && !cmd && words == 8 && !fs->domain) {
        fs->domain = 1;
        reply[1] = 9;
        reply[8] = 1; // root domain object ID
#ifdef NX_ARM32_PREPARED
        fprintf(stderr, "[a32] fsp-srv ConvertToDomain ok\n");
#endif
    } else if (fs && !control && cmd == 1 && pid && words == 10 && !fs->initialized) {
        // SetCurrentProcess binds this proxy to the owning NxArm32 instance.
        // Neither the guest PID nor its placeholder grants host file access.
        fs->initialized = 1;
#ifdef NX_ARM32_PREPARED
        fprintf(stderr, "[a32] fsp-srv SetCurrentProcess ok\n");
#endif
    } else if (fs && fs->initialized && !control && cmd == 1005 && !pid && words == 8) {
        reply[1] = 9; // GetGlobalAccessLogMode: disabled, matching PN's hle_fs.c.
    } else if (s->kind == SERVICE_MANAGER && !control && cmd == 0 && pid && words == 10 && !s->registered) {
        // RegisterClient binds the session to this instance. The reserved
        // u64 is not an authority or a host process identifier.
        s->registered = 1;
#ifdef NX_ARM32_PREPARED
        fprintf(stderr, "[a32] sm RegisterClient ok\n");
#endif
    } else if (control && cmd == 3 && !pid && words == 8) {
        reply[1] = 9; // QueryPointerBufferSize: no pointer buffer
    } else {
#ifdef NX_ARM32_PREPARED
        fprintf(stderr, "[a32] %s unsupported %s %u words %u pid %d registered %d\n",
                label, control ? "control" : "command", cmd, words, pid, s->registered);
        if (s->kind == SERVICE_MANAGER && !control && cmd == 1 && !pid && words == 10)
            fprintf(stderr, "[a32] sm GetService %s\n", sm_target(msg + cm + 16));
#endif
        return 0;
    }
    if (domain) {
        // Domain header, SFCO, then either output bytes or one object ID.
        memmove(reply + 8, reply + 4, 6 * sizeof *reply);
        memset(reply + 4, 0, 4 * sizeof *reply);
        reply[4] = returned != 0;
        reply[1] += 4;
    }
    memcpy(tls, reply, data + 4 * (reply[1] & 0x3ff));
    r[0] = 0;
    return 1;
}

static int exclusive_memory(NxArm32 *h) {
    if (active != &h->main_thread) return 0;
    for (unsigned i = 0; i < WORKERS; ++i) {
        Worker *w = &h->workers[i];
        if (w->state == STARTED && !w->thread.complete) return 0;
    }
    return 1;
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
    if (!exclusive_memory(h)) return BAD_STATE;
    if ((id == 4 || id == 5) && !reclaim(h)) {
        fail_locked(h, "cannot release ARM32 worker memory");
        return NO_RESOURCES;
    }
    if (id == 4 && touches_stack(h, r[0], r[2])) return 0xd401;
#ifdef NX_ARM32_PREPARED
    // PN retains the storage until pool finalization. Reject a heap
    // shrink, protection downgrade or move that could invalidate it.
    if (id == 1 && r[1] < h->memory.heap &&
        a32_pool_overlaps(&h->bindings, ARM32_HEAP_START + r[1], h->memory.heap - r[1])) {
        r[1] = 0;
        return BAD_STATE;
    }
    if ((id == 2 && r[2] != 3 && a32_pool_overlaps(&h->bindings, r[0], r[1])) ||
        (id == 4 && a32_pool_overlaps(&h->bindings, r[1], r[2]))) return BAD_STATE;
#endif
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

// The upper handle range is reserved for local kernel objects. Never
// recycle a handle number, even after its backing slot is reused.
static uint32_t object_handle(NxArm32 *h) {
    return OBJECT_BASE + ++h->object_serial;
}

static uint32_t create_transfer(NxArm32 *h, uint32_t addr, uint32_t bytes, uint32_t perm, uint32_t *out) {
    *out = 0;
    if (h->object_serial >= OBJECT_LIMIT) return NO_RESOURCES;
    if (perm != 3 && !exclusive_memory(h)) return BAD_STATE;
#ifdef NX_ARM32_PREPARED
    if (perm != 3 && a32_pool_overlaps(&h->bindings, addr, bytes)) return BAD_STATE;
#endif
    for (unsigned i = 0; i < TRANSFERS; ++i) {
        Transfer *v = &h->transfer[i];
        if (v->handle) continue;
        uint32_t rc = a32_mem_pin(&h->memory, addr, bytes, perm);
        if (h->memory.failed) fail_locked(h, "ARM32 transfer protection failure");
        if (rc) return rc;
        *out = object_handle(h);
        *v = (Transfer){*out, addr, bytes};
        return 0;
    }
    return NO_RESOURCES;
}

static GuestEvent *event_for(NxArm32 *h, uint32_t handle) {
    if (handle <= OBJECT_BASE) return NULL;
    for (unsigned i = 0; i < EVENTS; ++i) {
        GuestEvent *e = &h->events[i];
        if (handle == e->writer || handle == e->reader) return e;
    }
    return NULL;
}

static uint32_t create_event(NxArm32 *h, uint32_t *r) {
    r[1] = r[2] = 0;
    if (h->object_serial > OBJECT_LIMIT - 2) return NO_RESOURCES;
    for (unsigned i = 0; i < EVENTS; ++i) {
        GuestEvent *e = &h->events[i];
        if (e->writer || e->reader || e->waiters) continue;
        *e = (GuestEvent){0};
        r[1] = e->writer = object_handle(h);
        r[2] = e->reader = object_handle(h);
        return 0;
    }
    return NO_RESOURCES;
}

enum { VSYNC_NS = 1000000000 / 60 };

#ifdef NX_ARM32_PREPARED
// Mirror PN's hle_bind_system_event without calling the A64 guest_sym
// path. Keep the outer CPU (including its host return frame) intact.
// The nested SVC uses the same active thread, escape target and TLS.
static uint32_t sdk_event_call(const arm32_ctx_t *outer, uint32_t pc) {
    arm32_ctx_t nested = *outer;
    nested.r[1] = 1; // auto-clear
    nested.r[2] = 1; // inter-process event
    nested.r[3] = 0;
    nested.r[14] = ARM32_RETURN_SENTINEL;
    arm32_enter(&nested, pc);
    return nested.r[0];
}

static void bind_vsync(NxArm32 *h, arm32_ctx_t *c) {
    uint32_t addr = c->r[0], sp = c->r[13];
    if (c != &active->cpu || (sp & 7) || sp > active->stack_top ||
        active->stack_top - sp >= active->stack_bytes)
        stop("invalid ARM32 display callback context");
    if (!valid_entry(h, h->create_system_event) || !valid_entry(h, h->event_writer))
        stop("missing ARM32 SDK system event helper");
    pthread_mutex_lock(&h->lock);
    for (unsigned i = 0; i < EVENTS; ++i) {
        if (h->events[i].vsync_addr == addr) {
            pthread_mutex_unlock(&h->lock);
            c->r[0] = 0;
            return;
        }
    }
    if (h->creating_vsync) {
        pthread_mutex_unlock(&h->lock);
        c->r[0] = BAD_STATE;
        return;
    }
    h->creating_vsync = 1;
    uint32_t prior = OBJECT_BASE + h->object_serial;
    pthread_mutex_unlock(&h->lock);
    uint32_t result = sdk_event_call(c, h->create_system_event);
    uint32_t writer = result ? 0 : sdk_event_call(c, h->event_writer);
    pthread_mutex_lock(&h->lock);
    h->creating_vsync = 0;
    GuestEvent *event = event_for(h, writer);
    int ok = event && writer > prior && event->writer == writer && event->reader && !event->next_tick;
    if (ok) {
        event->vsync_addr = addr;
        event->next_tick = monotonic_ns() + VSYNC_NS;
        pthread_cond_broadcast(&h->changed);
    }
    pthread_mutex_unlock(&h->lock);
    if (!result && !ok) stop("invalid ARM32 SDK vsync event writer");
    c->r[0] = result;
    fprintf(stderr, "[a32] vi::GetDisplayVsyncEvent result 0x%x\n", result);
}
#endif

// No detached timer can outlive this instance. Materialize elapsed ticks
// on waits and resets. A delayed consumer sees one signal, never a burst.
static void refresh_vsync(GuestEvent *e, uint64_t now) {
    if (!e->next_tick || now < e->next_tick) return;
    e->next_tick += (1 + (now - e->next_tick) / VSYNC_NS) * VSYNC_NS;
    e->signaled = 1;
    ++e->generation;
}

static uint32_t change_event(NxArm32 *h, uint32_t id, uint32_t handle) {
    GuestEvent *e = event_for(h, handle);
    if (!e) return id == 0x17 && lookup(handle) ? BAD_STATE : BAD_HANDLE;
    if (id == 0x11) {
        if (handle != e->writer) return BAD_HANDLE;
        e->signaled = 1;
        ++e->generation;
        pthread_cond_broadcast(&h->changed);
    } else {
        if (id == 0x17 && handle != e->reader) return BAD_HANDLE;
        if (e->next_tick) refresh_vsync(e, monotonic_ns());
        if (id == 0x17 && !e->signaled) return BAD_STATE;
        e->signaled = 0;
    }
    return 0;
}

static uint32_t close_object(NxArm32 *h, uint32_t handle) {
    GuestEvent *e = event_for(h, handle);
    if (e) {
        e->next_tick = 0;
        e->vsync_addr = 0;
        if (handle == e->writer) e->writer = 0;
        else e->reader = 0;
        return 0;
    }
    for (unsigned i = 0; i < TRANSFERS; ++i) {
        Transfer *v = &h->transfer[i];
        if (handle != v->handle) continue;
        uint32_t rc = a32_mem_unpin(&h->memory, v->addr, v->bytes);
        if (h->memory.failed) fail_locked(h, "ARM32 transfer restore failure");
        if (!rc) *v = (Transfer){0};
        return rc;
    }
    return BAD_HANDLE;
}

// Locked on entry and return. Retain the resolved targets even if a guest
// closes a handle while the condition variable has released the mutex.
static uint32_t wait_threads(NxArm32 *h, uint32_t addr, uint32_t count, int64_t ns, uint32_t *index) {
    GuestThread *targets[64];
    GuestEvent *events[64] = {0};
    uint64_t observed[64] = {0};
    if (count > 64) return OUT_OF_RANGE;
    if (count && !guest_span(h, addr, 4 * count, 0)) return BAD_POINTER;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t handle = rd(h->window + addr + 4*i);
        targets[i] = lookup(handle);
        if (!targets[i]) {
            GuestEvent *e = event_for(h, handle);
            if (!e || handle != e->reader) return BAD_HANDLE;
            events[i] = e;
            observed[i] = e->generation;
        }
    }
    for (unsigned i = 0; i < count; ++i) {
        if (events[i]) ++events[i]->waiters;
        else ++targets[i]->waiters;
    }
#ifdef NX_A32_SYNC_TEST
    // The standalone test can close a handle precisely after registration.
    extern void a32_test_wait_registered(uint32_t caller, uint32_t count);
    a32_test_wait_registered(active->handle, count);
#endif
    uint64_t start = monotonic_ns();
    uint32_t result = CANCELLED;
    while (!h->stopping && !h->failure) {
        if (active->cancel) { active->cancel = 0; break; }
        int64_t limit = ns;
        uint64_t now = 0;
        for (unsigned i = 0; i < count; ++i) {
            GuestEvent *e = events[i];
            if (e && e->next_tick) {
                if (!now) now = monotonic_ns();
                uint64_t tick = e->next_tick;
                // A late host wake must not turn a shorter timeout into a signal.
                if (ns < 0 || tick <= start || tick - start <= (uint64_t)ns) {
                    refresh_vsync(e, now);
                    uint64_t deadline = e->next_tick - start;
                    if (limit < 0 || deadline < (uint64_t)limit) limit = (int64_t)deadline;
                }
            }
            // A signal followed immediately by clear must still release
            // callers registered at the instant of the signal.
            if (events[i] ? events[i]->signaled || events[i]->generation != observed[i]
                          : targets[i]->complete) {
                *index = i;
                result = 0;
                goto done;
            }
        }
        int rc = wait_changed(h, start, limit);
        if (rc == ETIMEDOUT && limit != ns) continue;
        if (rc == ETIMEDOUT) { result = TIMED_OUT; break; }
        if (rc) { fail_locked(h, "ARM32 synchronization failure"); break; }
    }
done:
    for (unsigned i = 0; i < count; ++i) {
        if (events[i]) --events[i]->waiters;
        else --targets[i]->waiters;
    }
    return result;
}

static int64_t duration_ns(uint32_t low, uint32_t high) {
    return (int64_t)(((uint64_t)high << 32) | low);
}

// The instance lock protects all queue transitions. Guest code also accesses
// the lock and condition words directly, so those operations must be atomic.
enum { WAITERS_BIT = 0x40000000 };

static GuestThread *pick_waiter(NxArm32 *h, WaitKind kind, uint32_t address) {
    GuestThread *best = NULL;
    for (unsigned i = 0; i <= WORKERS; ++i) {
        GuestThread *t = i ? &h->workers[i-1].thread : &h->main_thread;
        if (t->waiting != kind || (kind == ON_KEY ? t->key : t->mutex) != address) continue;
        if (!best || t->priority < best->priority ||
            (t->priority == best->priority && t->sequence < best->sequence)) best = t;
    }
    return best;
}

// Only aligned, writable words reach here. A sleeping thread keeps its own
// stack/TLS alive, and memory_service disallows remapping while workers run.
static uint32_t *sync_word(NxArm32 *h, uint32_t addr) {
    return (uint32_t *)(h->window + addr);
}

// Match PN's address arbiter. The guest also touches the word directly.
// The instance lock serializes comparison, queue registration and signaling.
static uint32_t address_service(NxArm32 *h, uint32_t id, const uint32_t *r) {
    uint32_t addr = r[0], mode = r[1], expected = r[2];
    if (mode > 2) return 0xf001; // InvalidEnumValue (SDK 8 A32)
    if (addr & 3) return BAD_ADDRESS;
    if (!guest_span(h, addr, 4, mode == 1 || (id == 0x35 && mode == 2))) return BAD_POINTER;
    uint32_t *word = sync_word(h, addr);
    if (id == 0x34) {
        uint32_t v = __atomic_load_n(word, __ATOMIC_SEQ_CST);
        do {
            if (mode == 2 ? v != expected : (int32_t)v >= (int32_t)expected) return BAD_STATE;
        } while (mode == 1 && !__atomic_compare_exchange_n(word, &v, v - 1, 0,
                                                           __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
        int64_t ns = duration_ns(r[3], r[4]);
        if (!ns) return TIMED_OUT;
        uint64_t start = monotonic_ns();
        active->mutex = addr;
        active->waiting = ON_ADDRESS;
        active->sequence = ++h->sequence;
#ifdef NX_A32_SYNC_TEST
        extern void a32_test_lock_registered(uint32_t handle);
        a32_test_lock_registered(active->handle);
#endif
        uint32_t status = 0;
        while (active->waiting && !h->stopping && !h->failure) {
            int rc = wait_changed(h, start, ns);
            if (rc == ETIMEDOUT) { status = TIMED_OUT; break; }
            if (rc) fail_locked(h, "ARM32 address wait failure");
        }
        active->waiting = NOT_WAITING;
        return status;
    }
    int32_t count = (int32_t)r[3];
    if (mode) {
        uint32_t next = expected + 1;
        if (mode == 2) {
            int n = 0;
            for (unsigned i = 0; i <= WORKERS; ++i) {
                GuestThread *t = i ? &h->workers[i-1].thread : &h->main_thread;
                if (t->waiting == ON_ADDRESS && t->mutex == addr) ++n;
            }
            if (n) next = count <= 0 ? expected - 2 : n <= count ? expected - 1 : expected;
        }
        if (!__atomic_compare_exchange_n(word, &expected, next, 0,
                                         __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return BAD_STATE;
    }
    int woken = 0;
    while (count <= 0 || woken < count) {
        GuestThread *t = pick_waiter(h, ON_ADDRESS, addr);
        if (!t) break;
        t->waiting = NOT_WAITING;
        ++woken;
    }
    if (woken) pthread_cond_broadcast(&h->changed);
    return 0;
}

static void handoff(NxArm32 *h, uint32_t addr) {
    GuestThread *next = pick_waiter(h, ON_MUTEX, addr);
    uint32_t value = 0;
    if (next) {
        next->waiting = NOT_WAITING;
        value = next->tag;
        if (pick_waiter(h, ON_MUTEX, addr)) value |= WAITERS_BIT;
    }
    __atomic_store_n(sync_word(h, addr), value, __ATOMIC_SEQ_CST);
    if (next) pthread_cond_broadcast(&h->changed);
}

static void signal_key(NxArm32 *h, uint32_t key, int32_t count) {
    GuestThread *t;
    while ((t = pick_waiter(h, ON_KEY, key))) {
        uint32_t *lock = sync_word(h, t->mutex);
        uint32_t old = __atomic_load_n(lock, __ATOMIC_SEQ_CST);
        while (!__atomic_compare_exchange_n(lock, &old, old ? old | WAITERS_BIT : t->tag,
                                             0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {}
        // A contended wake joins the mutex queue behind earlier peers.
        t->waiting = old ? ON_MUTEX : NOT_WAITING;
        if (old) t->sequence = ++h->sequence;
        if (count > 0 && !--count) break;
    }
    if (!pick_waiter(h, ON_KEY, key)) __atomic_store_n(sync_word(h, key), 0, __ATOMIC_SEQ_CST);
    pthread_cond_broadcast(&h->changed);
}

static uint32_t wait_lock(NxArm32 *h, uint32_t mutex, uint32_t key, uint32_t tag, int64_t ns) {
    GuestThread *t = active;
    t->mutex = mutex;
    t->tag = tag;
    t->key = key;
    t->sequence = ++h->sequence;
    t->waiting = key ? ON_KEY : ON_MUTEX;
    uint64_t start = monotonic_ns();
    if (key) {
        // The SDK can skip SignalProcessWideKey when it observes a zero
        // key. Publish the waiter before another guest can acquire the lock.
        __atomic_store_n(sync_word(h, key), 1, __ATOMIC_SEQ_CST);
        handoff(h, mutex);
    }
#ifdef NX_A32_SYNC_TEST
    extern void a32_test_lock_registered(uint32_t handle);
    a32_test_lock_registered(t->handle);
#endif
    while (t->waiting && !h->stopping && !h->failure) {
        int rc = wait_changed(h, start, ns);
        if (rc == ETIMEDOUT) {
            // On timeout the caller, not the kernel, retakes the mutex.
            WaitKind kind = t->waiting;
            t->waiting = NOT_WAITING;
            if (kind == ON_KEY && !pick_waiter(h, ON_KEY, key))
                __atomic_store_n(sync_word(h, key), 0, __ATOMIC_SEQ_CST);
            return TIMED_OUT;
        }
        if (rc) fail_locked(h, "ARM32 mutex wait failure");
    }
    t->waiting = NOT_WAITING;
    return 0;
}

static uint32_t lock_service(NxArm32 *h, uint32_t id, uint32_t *r) {
    uint32_t addr = id == 0x1a ? r[1] : r[0];
    if (!guest_span(h, addr, 4, 1)) return BAD_POINTER;
    switch (id) {
    case 0x1a: // ArbitrateLock. A changed owner means the SDK retries.
        if (__atomic_load_n(sync_word(h, addr), __ATOMIC_SEQ_CST) != (r[0] | WAITERS_BIT))
            return 0;
        if (!lookup(r[0])) return BAD_HANDLE;
        return wait_lock(h, addr, 0, r[2], -1);
    case 0x1b: // ArbitrateUnlock
        handoff(h, addr);
        return 0;
    case 0x1c: // WaitProcessWideKeyAtomic
        if (addr == r[1] || !guest_span(h, r[1], 4, 1)) return BAD_POINTER;
        return wait_lock(h, addr, r[1], r[2], duration_ns(r[3], r[4]));
    default: // SignalProcessWideKey
        signal_key(h, addr, (int32_t)r[1]);
        return 0;
    }
}

static void sleep_thread(NxArm32 *h, int64_t ns) {
    uint64_t start = monotonic_ns();
    while (!h->stopping && !h->failure) {
        int rc = wait_changed(h, start, ns);
        if (rc == ETIMEDOUT) break;
        if (rc) { fail_locked(h, "ARM32 sleep failure"); break; }
    }
}

// Called with the instance lock held. AArch32 passes the 64-bit subtype
// in r0 (low) and r3 (high). An unimplemented query stays visible to dispatch.
static int get_info(NxArm32 *h, uint32_t *r) {
    const uint32_t type = r[1], handle = r[2];
    const uint64_t sub = r[0] | ((uint64_t)r[3] << 32);
    const uint32_t process = 0xffff8001u;
    const uint32_t invalid_combination = 0xe801;
    uint32_t error = 0;
    uint64_t value = 0;
    if (type == 11) { // RandomEntropy: four stable words per process
        if (handle) error = BAD_HANDLE;
        else if (sub >= 4) error = OUT_OF_RANGE;
        else {
            uint32_t bit = 1u << sub;
            if (!(h->entropy_mask & bit)) {
                h->entropy[sub] = a32_entropy64();
                h->entropy_mask |= bit;
            }
            value = h->entropy[sub];
        }
    } else if (type == 8) { // DebuggerAttached
        if (handle) error = BAD_HANDLE;
        else if (sub) error = invalid_combination;
    } else {
        switch (type) {
        case 0: value = GUEST_CORES; break; // CreateThread accepts cores 0 through 3
        case 1: value = UINT64_MAX; break; // priorities 0 through 63
        case 2: value = ARM32_ALIAS_START; break;
        case 3: value = ARM32_ALIAS_SIZE; break;
        case 4: value = ARM32_HEAP_START; break;
        case 5: value = ARM32_HEAP_SIZE; break;
        case 6: value = DM_SWITCH_APP_POOL; break;
        case 7: value = DM_SWITCH_APP_POOL - h->memory.pool + h->memory.heap; break;
        case 12: value = ARM32_MOD_START; break;
        case 13: value = ARM32_HEAP_START + ARM32_HEAP_SIZE - ARM32_MOD_START; break;
        case 14: value = ARM32_STACK_START; break;
        case 15: value = ARM32_STACK_SIZE; break;
        case 16: value = h->sys_resource; break;
        case 17: case 21: case 22:
            if (h->sys_resource) return 0; // no separate system resource accounting yet
            if (type == 21) value = DM_SWITCH_APP_POOL;
            if (type == 22) value = DM_SWITCH_APP_POOL - h->memory.pool + h->memory.heap;
            break;
        case 18: value = h->title; break;
        case 20: break; // map user exception context only after validating inputs
        case 23: value = 1; break; // application
        case 24:
            for (unsigned i = 0; i < WORKERS; ++i) {
                Worker *w = &h->workers[i];
                if (w->state == EMPTY || (w->thread.closed && !w->thread.waiters &&
                    (w->state != STARTED || w->thread.complete))) ++value;
            }
            break;
        default: return 0;
        }
        if (handle != process) error = BAD_HANDLE;
        else if (sub) error = invalid_combination;
        else if (type == 20) {
            // Keep the argv block separate. Never return a host pointer.
            const uint32_t addr = ARM32_AUX_START + BLOCK;
            _Static_assert(ARM32_AUX_SIZE >= 2 * BLOCK, "ARM32 auxiliary space");
            if (!h->exception_page) {
                if (mprotect(h->window + addr, BLOCK, PROT_READ | PROT_WRITE)) error = NO_RESOURCES;
                else {
                    a32_mem_module(&h->memory, addr, BLOCK, 2);
                    h->exception_page = addr;
                }
            }
            value = h->exception_page;
        }
    }
#ifdef NX_ARM32_PREPARED
    if (!(h->info_seen & (UINT64_C(1) << type))) {
        h->info_seen |= UINT64_C(1) << type;
        fprintf(stderr, "[a32] GetInfo type %u result 0x%x\n", type, error);
    }
#endif
    r[0] = error;
    if (!error) {
        r[1] = (uint32_t)value;
        r[2] = (uint32_t)(value >> 32);
    }
    return 1;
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
    case 0x0d: case 0x0f: {
        r[0] = set_scheduling(h, id, r);
#ifdef NX_ARM32_PREPARED
        unsigned flag = id == 0x0d ? 1u : 2u;
        if (!(h->scheduling_seen & flag)) {
            h->scheduling_seen |= flag;
            fprintf(stderr, "[a32] %s result 0x%x\n",
                    id == 0x0d ? "SetThreadPriority" : "SetThreadCoreMask", r[0]);
        }
#endif
        break;
    }
    case 0x11: case 0x12: case 0x17:
        r[0] = change_event(h, id, r[0]);
        break;
    case 0x15: {
        uint32_t handle;
        r[0] = create_transfer(h, r[1], r[2], r[3], &handle);
        r[1] = handle;
#ifdef NX_ARM32_PREPARED
        fprintf(stderr, "[a32] CreateTransferMemory bytes %u perm %u result 0x%x\n", r[2], r[3], r[0]);
#endif
        break;
    }
    case 0x34: case 0x35:
        r[0] = address_service(h, id, r);
        break;
    case 0x45:
        r[0] = create_event(h, r);
        break;
    case 0x16: {
        if (r[0] > OBJECT_BASE) {
            r[0] = close_object(h, r[0]);
            break;
        }
        SmSession *session = sm_session(h, r[0]);
        if (session) {
            if (session->fs) --session->fs->refs;
            *session = (SmSession){0};
            r[0] = 0;
            break;
        }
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
    case 0x1a: case 0x1b: case 0x1c: case 0x1d:
        r[0] = lock_service(h, id, r);
        break;
    case 0x1f: {
        uint32_t handle = 0;
        r[0] = connect_port(h, r[1], &handle);
        r[1] = handle;
#ifdef NX_ARM32_PREPARED
        if (!r[0]) fprintf(stderr, "[a32] ConnectToNamedPort sm: ok\n");
        else fprintf(stderr, "[a32] ConnectToNamedPort result 0x%x\n", r[0]);
#endif
        break;
    }
    case 0x21:
        handled = send_sm(h, r);
        break;
    case 0x29:
        handled = get_info(h, r);
        break;
    default:
        handled = thread_query(id, r);
        break;
    }
    int interrupted = (id == 0x18 || id == 0x0b || id == 0x1a || id == 0x1c || id == 0x34) && (h->stopping || h->failure);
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
#ifdef NX_ARM32_PREPARED
    // The prepared route has no fallback. Record only the missing service
    // and its guest call site, never an IPC buffer or a host address.
    if (!active->service) {
        fprintf(stderr, "[a32] unsupported SVC 0x%02x at guest PC 0x%08x LR 0x%08x\n",
                id, c->r[15], c->r[14]);
        if (id == 0x29) fprintf(stderr, "[a32] GetInfo type %u\n", c->r[1]);
    }
#endif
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

static const char *startup_call(NxArm32 *h, const char *name, uint32_t pc,
                                uint32_t r0, uint32_t r1, int final) {
    const uint32_t args[] = {r0, r1, 0, 0};
    uint32_t result;
#ifdef NX_ARM32_PREPARED
    fprintf(stderr, "[a32] startup %s\n", name);
#else
    (void)name;
#endif
    const char *err = nxhost_arm32_call(h, pc, args, NULL, NULL, &result);
    if (err) return err;
    if (!final && h->main_thread.exited) return "ARM32 thread exited during initialization";
    return NULL;
}

const char *a32_run_main(NxArm32 *h) {
    if (!h || h->mode != NX_A32_EXECUTE || !h->count) return "ARM32 execution disabled";
    Startup *plan = &h->startup;
    if (plan->error) return plan->error;
    if (h->main_thread.exited) return "ARM32 main thread exited";
    if (plan->started) return "ARM32 startup already attempted";
    plan->started = 1;
    if (plan->direct) {
        const char *err = startup_call(h, "direct", h->banks[0].info.base, 0, h->main_thread.handle, 1);
        if (err) return err;
        return h->main_thread.exited ? NULL : "ARM32 entry returned without ExitThread";
    }

    // argv must outlive the setters and contain guest pointers exclusively.
    uint8_t *argv = h->window + ARM32_AUX_START;
    if (mprotect(argv, BLOCK, PROT_READ | PROT_WRITE)) return "cannot map ARM32 arguments";
    uint32_t words[] = {ARM32_AUX_START + 8, 0};
    memcpy(argv, words, sizeof words);
    memcpy(argv + 8, "game", 5);
    a32_mem_module(&h->memory, ARM32_AUX_START, BLOCK, 2);
    for (unsigned i = 0; i < STAGES; ++i) {
        if (i == GAME_MAIN) {
            for (size_t j = 0; j < h->count; ++j) {
                if (!plan->init[j]) continue;
                const char *err = startup_call(h, h->banks[j].name, plan->init[j], 0, 0, 0);
                if (err) return err;
            }
        }
        uint32_t arg = i == OS_INIT ? h->main_thread.handle : i == SET_ARGC ? 1 :
                       i == SET_ARGV ? ARM32_AUX_START : 0;
        const char *err = startup_call(h, startup_names[i], plan->stage[i], arg, 0, i == GAME_MAIN);
        if (err) return err;
    }
    return NULL; // nnMain may return normally, as in the ARM64 host.
}
