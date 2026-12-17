// PN's optional AArch32 pack consumer. The standard ARM64 loader never calls it.
#include "launch.h"
#include "memory.h"
#include "mii_romfs.h"
#ifdef NX_ARM32_PREPARED
#include "bridges.h"
#include "writer_stats.h"
#endif
#include "../map_limit.h"
#include "../audren_work.h"
#include "loader_internal.h"
#include "../../peanuts/import/nx_crypto.h"
#define DM_ARM32_IMPL
#include "arm32.h"
#include <dirent.h>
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
#ifdef NX_ARM32_PREPARED
    WORKERS = 64,
#else
    WORKERS = 8,
#endif
    GUEST_CORES = 0xf, HEADER = 68, PREFIX = HEADER + 32, RECORD = 60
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

#ifdef NX_ARM32_PREPARED
typedef struct {
    uint64_t window_start;
    WriterTotals slots[WR_PHASES][A32_NVN_LIMIT];
} WriterLog;
#endif

// Each host thread owns its CPU, callback binding and escape target. Only
// the caller manages pthread handles. No process-wide ARM64 scheduler state.
typedef struct {
    NxArm32 *host;
    arm32_ctx_t cpu;
    jmp_buf escape;
    const char *trap;
    NxArm32Service service;
    void *user;
#ifdef NX_ARM32_PREPARED
    unsigned rd_slot;
    A32ThreadStats timing;
    WriterLog *writer_log;
    WriterSpan *writer_span;
    int writer_unavailable;
    uint32_t trace_n[256];   // DM_A32_TRACE: calls seen of each kind (hashed), this thread only
#endif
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
    int external_stack;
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

enum { SM_SLOTS = 8, SM_BASE = 0x30000000, FS_OBJ_SLOTS = 64 };
typedef enum { SERVICE_MANAGER, LOG_SERVICE, LOGGER, FS_PROXY, AUDIO_SERVICE } SessionKind;
typedef enum {
    FS_OBJ_NONE = 0,
    FS_OBJ_STORAGE,
    FS_OBJ_FILESYSTEM,
    FS_OBJ_FILE,
    FS_OBJ_DIR
} FsObjKind;
typedef struct {
    uint32_t id;
    FsObjKind kind;
    int ro, fd, mode;
    DIR *dir;
    char path[512];
} FsObj;
// Cloned sessions share one filesystem proxy and its domain object.
typedef struct {
    unsigned refs;
    int domain, initialized, released;
    uint32_t next_obj;
    FsObj objs[FS_OBJ_SLOTS];
} FsProxy;
typedef struct { uint32_t handle, addr, bytes, refs; } Transfer;
typedef enum { AUDIO_MANAGER, AUDIO_RENDERER, AUDIO_DEVICE, AUDIO_OUT_MANAGER, AUDIO_OUT } AudioKind;
typedef struct {
    uint8_t valid[4], loop[4], play, use;
    uint32_t remain[4], len[4];
    uint32_t rate, idx, consumed;
    float pitch;
    double frac;
    uint64_t played;
} AudioVoice;
typedef struct {
    uint32_t id;
    AudioKind kind;
    uint32_t rate, samples, mix_buffers, submixes, voice_count, sink_count, effect_count;
    uint32_t revision, limit;
    int started, update_logged;
    uint64_t elapsed_frames, last_frame_ns;
    AudioVoice *voices;
    Transfer *work;
    struct AudioMixer *mixer; // PN builds: the voices mixed to the device (audren_ipc.inc)
    struct AudioOutStream *stream; // PN builds: an audout:u stream (audout_ipc.inc)
} AudioObject;
typedef struct {
    unsigned refs;
    int domain;
    uint32_t next_id;
    AudioObject objects[SM_SLOTS];
} AudioSession;
static void audio_mixer_free(AudioObject *obj);
typedef struct {
    uint32_t handle;
    SessionKind kind;
    int registered, closed;
    FsProxy *fs;
    AudioSession *audio;
} SmSession;

enum { EVENTS = 32, TRANSFERS = 32, OBJECT_BASE = 0x38000000,
       OBJECT_LIMIT = 0x3ffffffe - OBJECT_BASE };
typedef struct {
    uint32_t writer, reader;
    unsigned waiters;
    int signaled;
    uint64_t generation;
    uint32_t vsync_addr;
    uint64_t next_tick;
    AudioObject *renderer;
} GuestEvent;

#ifdef NX_ARM32_PREPARED
typedef struct { _Alignas(64) pthread_mutex_t mu; } GfxReader;
#endif

struct NxArm32 {
    uint32_t object_serial;
    Transfer transfer[TRANSFERS];
    GuestEvent events[EVENTS];
#ifdef NX_ARM32_PREPARED
    A32Bindings bindings;
    uint32_t create_system_event, event_writer, oe_msg_ev;
    int creating_vsync;
#endif
    SmSession sm[SM_SLOTS];
    AudioSession audio[SM_SLOTS];
    uint32_t audio_volume_bits;
    int audio_volume_set;
    FsProxy proxies[SM_SLOTS];
    int romfs_fd;
    uint8_t *mii_model;
    size_t mii_bytes;
    uint64_t romfs_bytes;
    char save_dir[512];
#ifdef NX_ARM32_PREPARED
    unsigned storage_reads, cache_seen;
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
#ifdef NX_ARM32_PREPARED
    // Separate graphics/NVN lock so blocking GPU calls do not stall kernel SVCs.
    // Lock order is always gfx_lock before lock.
    pthread_mutex_t gfx_wr_lock;
    GfxReader *gfx_rd_locks;
    // Reader slots a writer locks: 1 + the highest slot of a thread created so far (gfx_slot_used). Changed and read
    // only with gfx_wr_lock held; gfx_held is how many the current writer took, for its release.
    unsigned gfx_slots, gfx_held;
    int writer_stats;
#endif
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

#ifdef NX_ARM32_PREPARED
// One private cache line per possible guest thread, including idle slots.
// Allocate separately because calloc for NxArm32 need not be 64-byte aligned.
static int gfx_init(NxArm32 *h) {
    void *mem = NULL;
    if (posix_memalign(&mem, _Alignof(GfxReader), (WORKERS + 1) * sizeof(GfxReader))) return 0;
    if (pthread_mutex_init(&h->gfx_wr_lock, NULL)) { free(mem); return 0; }
    h->gfx_rd_locks = mem;
    h->gfx_slots = 1;   // the main thread's slot; CreateThread adds the others as threads appear
    h->main_thread.rd_slot = 0;
    for (unsigned i = 0; i <= WORKERS; ++i) {
        if (pthread_mutex_init(&h->gfx_rd_locks[i].mu, NULL)) {
            while (i) pthread_mutex_destroy(&h->gfx_rd_locks[--i].mu);
            pthread_mutex_destroy(&h->gfx_wr_lock);
            free(mem);
            h->gfx_rd_locks = NULL;
            return 0;
        }
        if (i) h->workers[i - 1].thread.rd_slot = i;
    }
    return 1;
}

static void gfx_destroy(NxArm32 *h) {
    for (unsigned i = 0; i <= WORKERS; ++i) pthread_mutex_destroy(&h->gfx_rd_locks[i].mu);
    free(h->gfx_rd_locks);
    pthread_mutex_destroy(&h->gfx_wr_lock);
}

static void gfx_rdlock(NxArm32 *h, GuestThread *t) {
    pthread_mutex_lock(&h->gfx_rd_locks[t ? t->rd_slot : 0].mu);
}
static void gfx_rdunlock(NxArm32 *h, GuestThread *t) {
    pthread_mutex_unlock(&h->gfx_rd_locks[t ? t->rd_slot : 0].mu);
}
// A writer locks the slots of threads that exist, not all WORKERS + 1: a thread gets its slot in CreateThread, which
// holds the write lock, so no thread can read in a slot the current writer did not take.
static void gfx_wrlock(NxArm32 *h) {
    pthread_mutex_lock(&h->gfx_wr_lock);
    unsigned n = h->gfx_slots;
    for (unsigned i = 0; i < n; ++i) pthread_mutex_lock(&h->gfx_rd_locks[i].mu);
    h->gfx_held = n;
}
static void gfx_release_writer(NxArm32 *h, unsigned n) {
    while (n) pthread_mutex_unlock(&h->gfx_rd_locks[--n].mu);
    pthread_mutex_unlock(&h->gfx_wr_lock);
}
static void gfx_wrunlock(NxArm32 *h) { gfx_release_writer(h, h->gfx_held); }
// A thread now uses this slot: later writers lock it too. Called with the write lock held (CreateThread's guard).
static void gfx_slot_used(NxArm32 *h, unsigned slot) {
    if (slot >= h->gfx_slots) h->gfx_slots = slot + 1;
}

static int __attribute__((unused)) gfx_trywrlock(NxArm32 *h) {
    int err = pthread_mutex_trylock(&h->gfx_wr_lock);
    if (err) return err;
    unsigned n = h->gfx_slots;
    for (unsigned i = 0; i < n; ++i) {
        err = pthread_mutex_trylock(&h->gfx_rd_locks[i].mu);
        if (err) { gfx_release_writer(h, i); return err; }
    }
    h->gfx_held = n;
    return 0;
}
#endif

static int init_sync(NxArm32 *h) {
    if (pthread_mutex_init(&h->lock, NULL)) return 0;
#ifdef NX_ARM32_PREPARED
    const char *stats = getenv("DM_A32_WRITER_STATS");
    h->writer_stats = stats && !strcmp(stats, "1");
    if (!gfx_init(h)) {
        pthread_mutex_destroy(&h->lock);
        return 0;
    }
#endif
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
    if (!ok) {
#ifdef NX_ARM32_PREPARED
        gfx_destroy(h);
#endif
        pthread_mutex_destroy(&h->lock);
    }
    return ok;
}

static void fs_obj_close(FsObj *o) {
    if (!o || o->kind == FS_OBJ_NONE) return;
    if (o->kind == FS_OBJ_FILE && o->fd >= 0) close(o->fd);
    if (o->kind == FS_OBJ_DIR && o->dir) closedir(o->dir);
    *o = (FsObj){0};
    o->fd = -1;
}

static void fs_proxy_release(FsProxy *fs) {
    if (!fs) return;
    for (unsigned i = 0; i < FS_OBJ_SLOTS; ++i) fs_obj_close(&fs->objs[i]);
    *fs = (FsProxy){0};
}

void nxhost_arm32_close(NxArm32 *h) {
    if (!h) return;
    if (h->sync_ready) {
        if (!shutdown_workers(h)) return; // never unmap a live worker
#ifdef NX_ARM32_PREPARED
        a32_close_pools(&h->bindings);
        gfx_destroy(h);
#endif
        pthread_cond_destroy(&h->changed);
        pthread_mutex_destroy(&h->lock);
    }
    for (unsigned i = 0; i < SM_SLOTS; ++i) {
        fs_proxy_release(&h->proxies[i]);
        for (unsigned j = 0; j < SM_SLOTS; ++j) {
            audio_mixer_free(&h->audio[i].objects[j]);
            free(h->audio[i].objects[j].voices);
            h->audio[i].objects[j].voices = NULL;
        }
    }
    for (size_t i = 0; i < MODULES; ++i)
        if (h->banks[i].mapping) munmap(h->banks[i].mapping, h->banks[i].length);
    free(h->mii_model);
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

// Align the 4 GiB guest window to 64 KiB so guest 64 KiB pool alignments
// stay preserved in host/Vulkan address space.
static uint8_t *reserve_window(void) {
    enum { WINDOW_ALIGN = 65536 };
    void *raw = mmap(NULL, (size_t)WINDOW + WINDOW_ALIGN, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (raw == MAP_FAILED) return NULL;
    uintptr_t base = (uintptr_t)raw;
    uintptr_t aligned = (base + WINDOW_ALIGN - 1) & ~(uintptr_t)(WINDOW_ALIGN - 1);
    size_t lead = aligned - base, trail = WINDOW_ALIGN - lead;
    if (lead) munmap(raw, lead);
    if (trail) munmap((uint8_t *)aligned + WINDOW, trail);
    return (uint8_t *)aligned;
}

#ifdef NX_ARM32_PREPARED
static void run_guest_callback(uint32_t pc, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3);
#endif

#ifdef NX_ARM32_PREPARED
// Scoping diagnostic for movie playback. At load: how many functions each module exports for
// the SDK movie library (movie::, with its classes), nn::mm and NVIDIA's OMX / NvOs / NvRm /
// NvMM layers. Every exported function is kept (address, size, name) so a guest abort's return
// addresses are named (break_symbol). Names and addresses only.
typedef struct { uint32_t addr, size, name; } A32Export;
static A32Export *g_exports;
static char *g_export_names;
static size_t g_nexports, g_export_bytes;

typedef struct {
    size_t module;
    unsigned total[6], classes;
    char class_name[64][48];
    unsigned class_count[64];
    int sizing;
} MediaExports;

static void media_export(void *ctx, const char *name, uint32_t guest, uint32_t size) {
    static const char *const keys[6] = {"5movie", "2nn2mm", "OMX", "NvOs", "NvRm", "NvMM"};
    MediaExports *m = ctx;
    size_t len = strlen(name);
    if (m->sizing) {
        ++g_nexports;
        g_export_bytes += len + 1;
        return;
    }
    if (g_exports && g_export_names) {
        g_exports[g_nexports] = (A32Export){guest & ~1u, size, (uint32_t)g_export_bytes};
        memcpy(g_export_names + g_export_bytes, name, len + 1);
        ++g_nexports;
        g_export_bytes += len + 1;
    }
    for (unsigned k = 0; k < 6; ++k) {
        if (!strstr(name, keys[k]) && !(k == 4 && strstr(name, "nvdrv"))) continue;
        ++m->total[k];
        // movie::<Class>: _ZN5movie<len><Class>...
        if (!k && !strncmp(name, "_ZN5movie", 9) && name[9] >= '1' && name[9] <= '9') {
            char *rest;
            unsigned long n = strtoul(name + 9, &rest, 10);
            if (n && n < 47 && strlen(rest) >= n) {
                char cls[48];
                memcpy(cls, rest, n);
                cls[n] = 0;
                unsigned c = 0;
                while (c < m->classes && strcmp(m->class_name[c], cls)) ++c;
                if (c == m->classes && m->classes < 64) memcpy(m->class_name[m->classes++], cls, n + 1);
                if (c < m->classes) ++m->class_count[c];
            }
        }
        return;
    }
}

// movie::Decoder take-over (movie_glue.inc)
#include "movie.h"
enum { A32_MOVIE_FIRST = 0x9400 };
static void movie_bind(A32Set *set);

// nn::album imports no binding took over: their SDK code asks the service manager for capsrv,
// which this host does not serve, so the first call from one stops the game (Pikmin 3 Deluxe's
// camera). Logged at load, so a missing album binding is named before it is called.
static void list_unbound_album(const A32Set *set) {
    for (size_t i = 0; i < set->count; ++i) {
        const Module *m = &set->modules[i];
        for (unsigned plt = 0; plt < 2; ++plt) {
            uint32_t bytes = m->tag[plt ? PLTRELSZ : RELSZ], base = m->tag[plt ? JMPREL : REL];
            for (uint32_t off = 0; off + 8 <= bytes; off += 8) {
                const uint8_t *r = m->data + base + off;
                uint32_t info = rd(r + 4), kind = info & 255;
                if (kind != 21 && kind != 22) continue;
                const uint8_t *sym = m->data + m->tag[SYMTAB] + 16 * (info >> 8);
                const char *name = (const char *)m->data + m->tag[STRTAB] + rd(sym);
                if (strncmp(name, "_ZN2nn5album", 12) || sym[14] || sym[15]) continue;
                uint32_t value = rd(m->data + rd(r));
                if (value - ARM32_HLE_BASE < 4u * ARM32_HLE_MAX_SLOTS) continue;
                fprintf(stderr, "[a32] nn::album import not bound: m%zu %s\n", i, name);
            }
        }
    }
}

static int export_order(const void *a, const void *b) {
    const A32Export *x = a, *y = b;
    return x->addr < y->addr ? -1 : x->addr > y->addr;
}

static void list_media_exports(const A32Set *set) {
    MediaExports m = {0};
    free(g_exports);
    free(g_export_names);
    g_exports = NULL;
    g_export_names = NULL;
    g_nexports = g_export_bytes = 0;
    m.sizing = 1;
    for (m.module = 0; m.module < set->count; ++m.module) a32_each_function(set, m.module, media_export, &m);
    size_t count = g_nexports, bytes = g_export_bytes;
    g_exports = calloc(count ? count : 1, sizeof *g_exports);
    g_export_names = malloc(bytes ? bytes : 1);
    g_nexports = g_export_bytes = 0;
    m.sizing = 0;
    for (m.module = 0; m.module < set->count; ++m.module) {
        fprintf(stderr, "[a32] export module m%zu at %08x size %x\n", m.module,
                set->modules[m.module].base, set->modules[m.module].size);
        unsigned before[6];
        memcpy(before, m.total, sizeof before);
        a32_each_function(set, m.module, media_export, &m);
        fprintf(stderr, "[a32] export m%zu media functions: movie %u, nn::mm %u, OMX %u, NvOs %u, NvRm/nvdrv %u, NvMM %u\n",
                m.module, m.total[0] - before[0], m.total[1] - before[1], m.total[2] - before[2],
                m.total[3] - before[3], m.total[4] - before[4], m.total[5] - before[5]);
    }
    for (unsigned c = 0; c < m.classes; ++c)
        fprintf(stderr, "[a32] export movie::%s %u functions\n", m.class_name[c], m.class_count[c]);
    if (g_exports && g_export_names) qsort(g_exports, g_nexports, sizeof *g_exports, export_order);
    else g_nexports = 0;
    fprintf(stderr, "[a32] export %zu functions kept for naming guest addresses\n", g_nexports);
}

// The exported function an address falls in, or the nearest one below it (outside: "past").
static void break_symbol(uint32_t word) {
    uint32_t pc = word & ~1u;
    size_t lo = 0, hi = g_nexports;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (g_exports[mid].addr <= pc) lo = mid + 1;
        else hi = mid;
    }
    if (!lo) {
        fprintf(stderr, "[a32] svcBreak   %08x: no export below\n", word);
        return;
    }
    const A32Export *e = &g_exports[lo - 1];
    int inside = pc - e->addr < e->size;
    fprintf(stderr, "[a32] svcBreak   %08x: %s%s+0x%x\n", word, inside ? "" : "past ",
            g_export_names + e->name, pc - e->addr);
}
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
    uint8_t *window = reserve_window();
    if (!window) err = "cannot reserve ARM32 window";
    else h->window = window;
    h->memory.window = h->window;
    h->memory.host_page = (uint32_t)page;
    h->title = pin->title;
    h->sys_resource = rd(pkg.meta + 0x14);
    h->memory.pool = DM_SWITCH_APP_POOL - STACK;
#ifdef NX_ARM32_PREPARED
    if (!err && h->mode == NX_A32_EXECUTE) {
        err = a32_bind_forced(&h->bindings, set, a32_find_host);
        h->bindings.window = h->window;
        h->bindings.map = map_graphics;
        h->bindings.callback = run_guest_callback;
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
        if (!err) list_media_exports(set);
        if (!err) movie_bind(set);
        if (!err) list_unbound_album(set);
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
        const char *save = getenv("DM_SAVE");
        if (save && save[0] && strlen(save) + 16 < sizeof h->save_dir)
            snprintf(h->save_dir, sizeof h->save_dir, "%s", save);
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

enum { ROMFS_PREFIX = 96, MAX_ROMFS_READ = 128 << 20, MAX_FILE_IO = 16 << 20 };

static uint64_t read_u64(const uint8_t *src) {
    return rd(src) | ((uint64_t)rd(src + 4) << 32);
}

static int read_exact(int fd, uint8_t *to, size_t n, uint64_t off, int *error) {
    while (n) {
        ssize_t got = pread(fd, to, n, (off_t)off);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) {
            if (error) *error = got < 0 ? errno : 0;
            return 0;
        }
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
        !read_exact(fd, hdr, sizeof hdr, 0, NULL) || memcmp(hdr, "PNROMFS1", 8) ||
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
static void movie_dispatch(NxArm32 *h, unsigned method, arm32_ctx_t *c);
static void bind_hid_event(NxArm32 *h, arm32_ctx_t *c);
static void bind_oe_msg_event(NxArm32 *h, arm32_ctx_t *c);
static void bind_sys_event(NxArm32 *h, arm32_ctx_t *c, uint32_t ev_addr, int signal, int ret_res);
static int valid_entry(const NxArm32 *h, uint32_t pc);
static _Thread_local arm32_ctx_t *active_cpu;
static _Thread_local uint32_t active_cb_pc;
static _Thread_local int gfx_lock_mode;

static uint64_t monotonic_ns(void);

static int writer_enabled(GuestThread *t, uint32_t slot) {
    if (!t->host->writer_stats || slot - A32_NVN_FIRST >= A32_NVN_LIMIT || t->writer_unavailable)
        return 0;
    if (!t->writer_log) {
        t->writer_log = calloc(1, sizeof *t->writer_log);
        if (!t->writer_log) {
            t->writer_unavailable = 1;
            fprintf(stderr, "[a32-writer] thread=0x%x counters unavailable\n", t->handle);
            return 0;
        }
        t->writer_log->window_start = monotonic_ns();
    }
    return 1;
}

static void writer_report(GuestThread *t, uint64_t now) {
    static const char *const phase_names[] = {"direct", "retry", "completion"};
    WriterLog *log = t->writer_log;
    if (!log) return;
#ifdef __ANDROID__
    int tid = gettid();
#else
    int tid = 0;
#endif
    for (unsigned phase = 0; phase < WR_PHASES; ++phase) {
        for (unsigned i = 0; i < A32_NVN_LIMIT; ++i) {
            WriterTotals *v = &log->slots[phase][i];
            if (!v->calls) continue;
            fprintf(stderr,
                    "[a32-writer] thread=0x%x tid=%d slot=0x%x phase=%s startNs=%llu endNs=%llu "
                    "calls=%u acquisitions=%u waitNs=%llu holdNs=%llu maxHoldNs=%llu retiredNs=%llu\n",
                    t->handle, tid, A32_NVN_FIRST + i, phase_names[phase],
                    (unsigned long long)log->window_start, (unsigned long long)now,
                    v->calls, v->acquisitions, (unsigned long long)v->wait_ns,
                    (unsigned long long)v->hold_ns, (unsigned long long)v->max_hold_ns,
                    (unsigned long long)v->retired_ns);
            *v = (WriterTotals){0};
        }
    }
    log->window_start = now;
}

static void writer_finish(GuestThread *t, uint32_t slot, WriterPhase phase,
                          const WriterSpan *span, uint64_t retired_ns, uint64_t now) {
    WriterLog *log = t->writer_log;
    writer_record(&log->slots[phase][slot - A32_NVN_FIRST], span, retired_ns);
    if (now - log->window_start >= 5000000000ull) writer_report(t, now);
}

// Re-enter ARM32 guest code for an NVN command-buffer memory callback while
// releasing gfx_lock so the callback can invoke nvnCommandBufferAddCommandMemory.
static void run_guest_callback(uint32_t pc, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) {
    GuestThread *t = active;
    if (!t || !t->host) return;
    NxArm32 *h = t->host;
    if (!valid_entry(h, pc)) return;
    arm32_ctx_t *outer_cpu = active_cpu;
    uint32_t sp = outer_cpu && outer_cpu->r[13] ? outer_cpu->r[13] : t->stack_top;
    if (sp < 32) return;
    arm32_ctx_t nested = {
        .guest_base = h->window, .mod_dir = h->directory, .tls32 = t->tls,
        .tpidrurw = outer_cpu ? outer_cpu->tpidrurw : t->cpu.tpidrurw,
        .svc_tramp = (void *)arm32_svc_trampoline,
        .hle_tramp = (void *)arm32_hle_trampoline,
        .cntpct_tramp = (void *)arm32_cntpct_trampoline,
        .fallback_tramp = (void *)arm32_fallback_trampoline,
    };
    nested.r[0] = r0; nested.r[1] = r1; nested.r[2] = r2; nested.r[3] = r3;
    nested.r[13] = (sp - 16u) & ~7u;
    nested.r[14] = ARM32_RETURN_SENTINEL;
    uint32_t prev_cb = active_cb_pc;
    active_cb_pc = pc;
    int saved_mode = gfx_lock_mode;
    gfx_lock_mode = 0;
    WriterSpan *outer_writer = t->writer_span;
    t->writer_span = NULL;
    if (saved_mode == 1) gfx_rdunlock(h, t);
    else {
        if (outer_writer) writer_pause(outer_writer, monotonic_ns());
        gfx_wrunlock(h);
    }
    arm32_enter(&nested, pc);
    if (saved_mode == 1) gfx_rdlock(h, t);
    else {
        uint64_t requested = outer_writer ? monotonic_ns() : 0;
        gfx_wrlock(h);
        if (outer_writer) writer_acquired(outer_writer, requested, monotonic_ns());
    }
    t->writer_span = outer_writer;
    gfx_lock_mode = saved_mode;
    active_cb_pc = prev_cb;
    active_cpu = outer_cpu;
}

// The presenting thread alone pays for slot counting, during trace windows.
static _Thread_local struct {
    uint64_t rd_ns, wr_ns, wr_hold_ns;
    unsigned reads, writes, retries;
    unsigned counts[A32_FORCE_LIMIT + A32_NVN_LIMIT];
} gfx_stats;

static void gfx_timed(A32ThreadStats *s, uint32_t slot, int rd, uint64_t start) {
    uint64_t ns = monotonic_ns() - start;
    s->lock += ns;
    if (rd) {
        ++gfx_stats.reads;
        gfx_stats.rd_ns += ns;
        return;
    }
    ++gfx_stats.writes;
    gfx_stats.wr_ns += ns;
    unsigned idx = slot >= A32_NVN_FIRST ? A32_FORCE_LIMIT + (slot - A32_NVN_FIRST) : slot - A32_FORCE_FIRST;
    if (idx < A32_FORCE_LIMIT + A32_NVN_LIMIT) ++gfx_stats.counts[idx];
}

// Owned by the presenting guest thread. Wall time outside these bridges
// includes translated guest execution, tick reads and time off CPU.
static void report_present(GuestThread *t, unsigned frame) {
    A32ThreadStats *s = &t->timing;
    if (s->start && !a32_diag_report(frame)) return;
    struct timespec ts = {0};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    uint64_t cpu = (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
    uint64_t now = monotonic_ns();
    if (s->start) {
        uint64_t wall = now - s->start;
        unsigned top_s[3] = {0}, top_c[3] = {0};
        for (unsigned i = 0; i < A32_FORCE_LIMIT + A32_NVN_LIMIT; ++i) {
            unsigned c = gfx_stats.counts[i];
            if (!c || c <= top_c[2]) continue;
            uint32_t sl = i < A32_FORCE_LIMIT ? A32_FORCE_FIRST + i : A32_NVN_FIRST + (i - A32_FORCE_LIMIT);
            if (c > top_c[0]) {
                top_s[2] = top_s[1]; top_c[2] = top_c[1];
                top_s[1] = top_s[0]; top_c[1] = top_c[0];
                top_s[0] = sl; top_c[0] = c;
            } else if (c > top_c[1]) {
                top_s[2] = top_s[1]; top_c[2] = top_c[1];
                top_s[1] = sl; top_c[1] = c;
            } else {
                top_s[2] = sl; top_c[2] = c;
            }
        }
        fprintf(stderr, "[a32] presenter through present=%u wall=%.2fms cpu=%.2fms outside=%.2fms hle=%u/%.2fms gfxLock=%.2fms rd=%u/%.2fms wr=%u/%.2fms wrHold=%.2fms topWr=0x%x/%u,0x%x/%u,0x%x/%u retries=%u nvnWaitOrSubmit=%.2fms svc=%u/%.2fms syncSvc=%.2fms\n",
                frame, wall / 1e6, (cpu - s->cpu_start) / 1e6,
                (wall - s->hle - s->svc) / 1e6, s->calls, s->hle / 1e6,
                s->lock / 1e6, gfx_stats.reads, gfx_stats.rd_ns / 1e6, gfx_stats.writes,
                gfx_stats.wr_ns / 1e6, gfx_stats.wr_hold_ns / 1e6,
                top_s[0], top_c[0], top_s[1], top_c[1], top_s[2], top_c[2],
                gfx_stats.retries,
                s->wait / 1e6, s->services, s->svc / 1e6, s->sync / 1e6);
    }
    memset(&gfx_stats, 0, sizeof gfx_stats);
    *s = (A32ThreadStats){0};
    if (frame < A32_DIAG_LIMIT) {
        s->start = now;
        s->cpu_start = cpu;
    }
}
#endif

#ifdef NX_ARM32_PREPARED
// DM_A32_TRACE=<n>: a diagnostic trace of the game's calls into PN, for a game that stops without an error (a waiting loop). Each guest thread logs
// the first n calls of each service call and SVC, then every 1024th, with its arguments, return address and result. NVN calls are left out
// (thousands a frame; the presenter's line counts them). Off by default; reads no guest memory beyond the registers.
static int trace_level = -1;
static int trace_on(void) {
    if (trace_level < 0) { const char *e = getenv("DM_A32_TRACE"); trace_level = e ? atoi(e) : 0; if (trace_level < 0) trace_level = 0; }
    return trace_level > 0;
}
static int trace_take(GuestThread *t, uint32_t key) {
    if (!t || !trace_on()) return 0;
    uint32_t n = ++t->trace_n[(key ^ key >> 8 ^ key >> 16) & 255];
    return n <= (uint32_t)trace_level || !(n & 1023);
}
static void trace_line(const char *kind, const char *name, uint32_t id, const uint32_t *a, uint32_t lr, const arm32_ctx_t *c) {
    fprintf(stderr, "[a32] trace thread 0x%x %s %s%s0x%x (0x%x, 0x%x, 0x%x, 0x%x) lr 0x%08x -> 0x%x 0x%x\n", active->handle, kind,
            name ? name : "", name ? " " : "", id, a[0], a[1], a[2], a[3], lr, c->r[0], c->r[1]);
}
#endif

static void hle_dispatch_body(uint32_t slot, arm32_ctx_t *c);
void arm32_hle_dispatch(uint32_t slot, arm32_ctx_t *c) {
#ifdef NX_ARM32_PREPARED
    if (slot < A32_NVN_FIRST && trace_take(active, slot)) {   // below NVN: services (movie slots sit above it)
        uint32_t a[4] = {c->r[0], c->r[1], c->r[2], c->r[3]}, lr = c->r[14];
        hle_dispatch_body(slot, c);
        trace_line("call", a32_forced_name(slot), slot, a, lr, c);
        return;
    }
#endif
    hle_dispatch_body(slot, c);
}

static void hle_dispatch_body(uint32_t slot, arm32_ctx_t *c) {
    if ((c->r[15] & 3) || slot >= ARM32_HLE_MAX_SLOTS) stop("bad ARM32 HLE address");
#ifdef NX_ARM32_PREPARED
    NxArm32 *h = active->host;
    // movie::Decoder (movie_glue.inc): no graphics lock, it may run guest code
    if (slot - A32_MOVIE_FIRST < A32_MOVIE_METHODS) {
        movie_dispatch(h, slot - A32_MOVIE_FIRST, c);
        return;
    }
    arm32_ctx_t *prev_cpu = active_cpu;
    active_cpu = c;
    A32WaitOp wait = {0};
    A32ThreadStats *s = &active->timing;
    uint64_t start = !prev_cpu && s->start ? monotonic_ns() : 0;
    int prev_mode = gfx_lock_mode;
    int rd = a32_slot_is_read_only(slot);
    int rc;
    WriterPhase phase = WR_DIRECT;
    for (;;) {
        WriterSpan span = {0};
        int measured = !rd && writer_enabled(active, slot);
        uint64_t lock_start = start || measured ? monotonic_ns() : 0;
        if (rd) gfx_rdlock(h, active);
        else gfx_wrlock(h);
        gfx_lock_mode = rd ? 1 : 2;
        uint64_t acquired = start || measured ? monotonic_ns() : 0;
        if (start) gfx_timed(s, slot, rd, lock_start);
        if (measured) {
            writer_acquired(&span, lock_start, acquired);
            active->writer_span = &span;
        }
        wait.read_only = rd;
        rc = a32_call_forced_wait(&h->bindings, slot, c->r, c->v, &wait);
        gfx_lock_mode = prev_mode;
        if (rd) {
            gfx_rdunlock(h, active);
        } else {
            uint64_t retired_start = 0;
            if (measured) {
                active->writer_span = NULL;
                retired_start = monotonic_ns();
                writer_pause(&span, retired_start);
            }
            a32_drain_retired_cmds(&h->bindings);
            uint64_t released = start || measured ? monotonic_ns() : 0;
            if (start) gfx_stats.wr_hold_ns += released - acquired;
            gfx_wrunlock(h);
            if (measured) writer_finish(active, slot, phase, &span, released - retired_start, released);
        }
        if (!rd || rc != A32_CALL_RETRY_WRLOCK) break;
        // No command was issued. Revalidate all guest objects after the gap.
        if (start) ++gfx_stats.retries;
        wait = (A32WaitOp){0};
        phase = WR_RETRY;
        rd = 0;
    }
    if (start) {
        ++s->calls;
        s->hle += monotonic_ns() - start;
    }
    if (rc == A32_CALL_VSYNC) {
        if (!prev_cpu && wait.diag_present) report_present(active, wait.diag_present);
        bind_vsync(h, c); active_cpu = prev_cpu; return;
    }
    if (rc == A32_CALL_HID_EVENT) { bind_hid_event(h, c); active_cpu = prev_cpu; return; }
    if (rc == A32_CALL_OE_MSG_EV) { bind_oe_msg_event(h, c); active_cpu = prev_cpu; return; }
    if (rc == A32_CALL_SYS_EV_UNSIG) { bind_sys_event(h, c, c->r[0], 0, 0); active_cpu = prev_cpu; return; }
    if (rc == A32_CALL_SYS_EV_SIG) { bind_sys_event(h, c, c->r[1], 1, 1); active_cpu = prev_cpu; return; }
    if (rc == A32_CALL_WAIT) {
        uint32_t res = 0;
        int32_t out_idx = 0;
        uint64_t wait_start = start ? monotonic_ns() : 0;
        a32_exec_wait(&wait, &res, &out_idx);
        int measured = writer_enabled(active, slot);
        WriterSpan span = {0};
        uint64_t done = start || measured ? monotonic_ns() : 0;
        gfx_wrlock(h);
        gfx_lock_mode = 2;
        uint64_t acquired = start || measured ? monotonic_ns() : 0;
        if (start) gfx_timed(s, slot, 0, done);
        if (measured) {
            writer_acquired(&span, done, acquired);
            active->writer_span = &span;
        }
        rc = a32_complete_wait(&h->bindings, &wait, c->r, res, out_idx);
        uint64_t retired_start = 0;
        if (measured) {
            active->writer_span = NULL;
            retired_start = monotonic_ns();
            writer_pause(&span, retired_start);
        }
        a32_drain_retired_cmds(&h->bindings);
        uint64_t released = start || measured ? monotonic_ns() : 0;
        if (start) gfx_stats.wr_hold_ns += released - acquired;
        gfx_lock_mode = prev_mode;
        gfx_wrunlock(h);
        if (measured) writer_finish(active, slot, WR_COMPLETE, &span, released - retired_start, released);
        if (start) {
            s->wait += done - wait_start;
            s->hle += monotonic_ns() - wait_start;
        }
    }
    if (!prev_cpu && wait.diag_present) report_present(active, wait.diag_present);
    active_cpu = prev_cpu;
    if (rc == -1) {
        const char *last = a32_last_nvn_name();
        fprintf(stderr, "[a32] invalid graphics arg slot 0x%x last_nvn %s r0=0x%x r1=0x%x r2=0x%x r3=0x%x sp=0x%x lr=0x%x\n",
                slot, last ? last : "none",
                c->r[0], c->r[1], c->r[2], c->r[3], c->r[13], c->r[14]);
        stop("invalid ARM32 graphics argument");
    }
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
#ifdef NX_ARM32_PREPARED
    t->writer_span = NULL;
    if (t->writer_log) {
        writer_report(t, monotonic_ns());
        free(t->writer_log);
        t->writer_log = NULL;
    }
#endif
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
        } else if (!t->external_stack) {
            uint8_t *base = h->window + (t->stack_top - STACK);
            memset(base, 0, STACK);
            if (mprotect(base, STACK, PROT_NONE)) return 0;
        }
        memset(h->window + t->tls, 0, BLOCK);
        if (mprotect(h->window + t->tls, BLOCK, PROT_NONE)) return 0;
        a32_mem_thread(&h->memory, t->stack_top, (t->mapped_stack || t->external_stack) ? 0 : STACK, t->tls, 0);
        *w = (Worker){0};
#ifdef NX_ARM32_PREPARED
        w->thread.rd_slot = i + 1;
#endif
    }
    return 1;
}

static int guest_bytes(NxArm32 *h, uint32_t addr, uint32_t bytes, int write);

// Protect the full extent and one guard block on either side of a live stack.
static int touches_stack(const NxArm32 *h, uint32_t addr, uint32_t bytes) {
    for (unsigned i = 0; i <= WORKERS; ++i) {
        if (i && h->workers[i - 1].state == EMPTY) continue;
        const GuestThread *t = i ? &h->workers[i - 1].thread : &h->main_thread;
        if (t->external_stack) continue;
#ifdef NX_ARM32_PREPARED
        uint32_t guard = t->mapped_stack ? 0 : BLOCK;
        uint32_t lo = t->mapped_stack ? t->mapped_stack->dst : t->stack_top - t->stack_bytes;
        uint32_t sz = t->mapped_stack ? t->mapped_stack->size : t->stack_bytes;
        if (overlaps(addr, bytes, lo - guard, sz + 2 * guard)) return 1;
#else
        if (overlaps(addr, bytes, t->stack_top - t->stack_bytes - BLOCK,
                     t->stack_bytes + 2*BLOCK)) return 1;
#endif
    }
    return 0;
}

static uint32_t create_worker(NxArm32 *h, const uint32_t *r, uint32_t *out) {
    // A32 puts priority in r0, entry/argument/SP in r1-r3 and processor in r4.
#ifndef NX_ARM32_PREPARED
    if (active != &h->main_thread) return BAD_STATE;
#endif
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
    int external = 0;
    uint32_t bytes = mapped ? (top - mapped->dst) : STACK;
#ifdef NX_ARM32_PREPARED
    if (mapped) {
        if ((top & 7) || mapped->in_use || mapped->size < A32_PAGE ||
            touches_stack(h, mapped->dst, mapped->size)) return BAD_ADDRESS;
    } else if (top < ARM32_STACK_START || top > ARM32_STACK_START + ARM32_STACK_SIZE) {
        // Horizon svcCreateThread accepts any writable guest stack (heap or .bss),
        // not only stacks mirrored into ARM32_STACK_START via svcMapMemory.
        if (top < 16 || (top & 7) ||
            (top >= ARM32_TLS_START && top < ARM32_TLS_START + ARM32_TLS_SIZE) ||
            !guest_bytes(h, top - 16, 16, 1)) return BAD_ADDRESS;
        external = 1;
        bytes = 0;
    } else {
        if (top < ARM32_STACK_START + bytes + BLOCK || top % BLOCK ||
            touches_stack(h, top - bytes, bytes) ||
            !a32_mem_free(&h->memory, top - bytes - BLOCK, BLOCK) ||
            !a32_mem_free(&h->memory, top, BLOCK) ||
            !a32_mem_free(&h->memory, top - bytes, bytes)) return BAD_ADDRESS;
    }
#else
    if (top > ARM32_STACK_START + ARM32_STACK_SIZE ||
        top < ARM32_STACK_START + bytes + BLOCK || bytes < BLOCK ||
        (!mapped && top % BLOCK) || (mapped && mapped->in_use) ||
        touches_stack(h, top - bytes, bytes) ||
        !a32_mem_free(&h->memory, top - bytes - BLOCK, BLOCK) ||
        !a32_mem_free(&h->memory, top, BLOCK) ||
        (!mapped && !a32_mem_free(&h->memory, top - bytes, bytes))) return BAD_ADDRESS;
#endif
    uint32_t tls = ARM32_TLS_START + (n + 1) * BLOCK;
    _Static_assert((WORKERS + 1) * BLOCK <= ARM32_TLS_SIZE, "worker TLS pool");
    uint8_t *base = h->window + (top - bytes);
    if (!mapped && !external && mprotect(base, STACK, PROT_READ | PROT_WRITE)) return NO_RESOURCES;
    if (mprotect(h->window + tls, BLOCK, PROT_READ | PROT_WRITE)) {
        if (!mapped && !external && mprotect(base, STACK, PROT_NONE)) fail_locked(h, "cannot restore ARM32 stack guard");
        return NO_RESOURCES;
    }
    GuestThread *t = &h->workers[n].thread;
    t->host = h;
#ifdef NX_ARM32_PREPARED
    t->rd_slot = n + 1;
    gfx_slot_used(h, t->rd_slot);   // under CreateThread's write lock (svc gfx_guard)
#endif
    t->entry = r[1];
    t->argument = r[2];
    t->priority = (uint8_t)r[0];
    t->core = (uint8_t)core;
    t->affinity = 1u << t->core;
    t->stack_top = top;
    t->mapped_stack = mapped;
    t->external_stack = external;
    t->stack_bytes = bytes;
    if (mapped) mapped->in_use = 1;
    a32_mem_thread(&h->memory, top, (mapped || external) ? 0 : STACK, tls, 1);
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
#ifdef NX_ARM32_PREPARED
    a32_thread_fault_init();
#endif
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
#ifndef NX_ARM32_PREPARED
    if (active != &h->main_thread) return BAD_STATE;
#endif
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
    if (contains(h->main_thread.stack_top - h->main_thread.stack_bytes,
                 h->main_thread.stack_bytes, addr, bytes) ||
        contains(active->stack_top - active->stack_bytes, active->stack_bytes, addr, bytes) ||
        contains(active->tls, BLOCK, addr, bytes)) return 1;
    for (unsigned i = 0; i < WORKERS; ++i) {
        if (h->workers[i].state == EMPTY) continue;
        const GuestThread *t = &h->workers[i].thread;
        if (contains(t->stack_top - t->stack_bytes, t->stack_bytes, addr, bytes)) return 1;
    }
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
    if (a32_mem_fast_ok(&h->memory, addr, bytes, write)) return h->window + addr;
    pthread_mutex_lock(&h->lock);
    int ok = guest_bytes(h, addr, bytes, write);
    pthread_mutex_unlock(&h->lock);
    return ok ? h->window + addr : NULL;
}

int a32_active_sdk_major(void) {
    return active ? (int)active->host->bindings.sdk_major : -1;
}

#include "movie_glue.inc"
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
                for (unsigned j = 0; j < FS_OBJ_SLOTS; ++j) fs->objs[j].fd = -1;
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

enum {
    RES_FS_PATH_NOT_FOUND = 0x00000202u,
    RES_FS_PATH_EXISTS    = 0x00000402u,
    RES_FS_TARGET_LOCKED  = 0x00000E02u,
    RES_FS_DIR_NOT_EMPTY  = 0x00001002u,
    RES_FS_NO_SPACE       = 0x00003C02u,
    RES_FS_INVALID_ARG    = 0x002EE202u,
    RES_FS_INVALID_PATH   = 0x002EE602u,
    RES_FS_UNSUPPORTED    = 0x00317E02u,
    FS_DIR_ENTRY_BYTES    = 0x310u,
    FS_MAX_SAVE_FILE      = 128u << 20
};

static uint32_t fs_errno_to_result(int e) {
    switch (e) {
    case ENOENT: case ENOTDIR: case EISDIR: return RES_FS_PATH_NOT_FOUND;
    case EEXIST: return RES_FS_PATH_EXISTS;
    case ENOTEMPTY: return RES_FS_DIR_NOT_EMPTY;
    case ENOSPC: case EDQUOT: return RES_FS_NO_SPACE;
    case EACCES: case EROFS: case EPERM: return RES_FS_TARGET_LOCKED;
    default: return RES_FS_INVALID_ARG;
    }
}

// A domain object is scoped to the proxy, including all its clones. A
// closed ID is never recycled during that proxy's lifetime.
static FsObj *fs_obj_find(FsProxy *fs, uint32_t id) {
    if (!id) return NULL;
    for (unsigned i = 0; i < FS_OBJ_SLOTS; ++i)
        if (fs->objs[i].kind != FS_OBJ_NONE && fs->objs[i].id == id) return &fs->objs[i];
    return NULL;
}

static FsObj *fs_obj_alloc(FsProxy *fs, FsObjKind kind) {
    if (fs->next_obj >= UINT32_MAX - 1) return NULL;
    for (unsigned i = 0; i < FS_OBJ_SLOTS; ++i) {
        if (fs->objs[i].kind != FS_OBJ_NONE) continue;
        fs->objs[i] = (FsObj){.id = 1 + ++fs->next_obj, .kind = kind, .fd = -1};
        return &fs->objs[i];
    }
    return NULL;
}

static int mkdir_p(const char *path) {
    char tmp[512];
    size_t len = strlen(path);
    if (!len || len >= sizeof tmp) return 0;
    memcpy(tmp, path, len + 1);
    for (char *p = tmp + 1; *p; ++p) {
        if (*p != '/') continue;
        *p = '\0';
        if (mkdir(tmp, 0700) && errno != EEXIST) return 0;
        *p = '/';
    }
    return !mkdir(tmp, 0700) || errno == EEXIST;
}

static int rm_children(const char *dir, int depth) {
    if (depth > 32) { errno = ELOOP; return -1; }
    DIR *d = opendir(dir);
    if (!d) return -1;
    struct dirent *e;
    int rc = 0;
    while (!rc && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char child[1024];
        if (snprintf(child, sizeof child, "%s/%s", dir, e->d_name) >= (int)sizeof child) {
            errno = ENAMETOOLONG; rc = -1; break;
        }
        struct stat st;
        if (lstat(child, &st)) { rc = -1; break; }
        if (S_ISDIR(st.st_mode)) {
            rc = rm_children(child, depth + 1);
            if (!rc) rc = rmdir(child);
        } else {
            rc = unlink(child);
        }
    }
    int saved = errno;
    closedir(d);
    errno = saved;
    return rc;
}

static int fs_read_x_path(NxArm32 *h, const uint8_t *msg, unsigned x_off, unsigned idx,
                          char *out, size_t out_sz) {
    const uint8_t *d = msg + x_off + 8u * idx;
    uint32_t w0 = rd(d), addr = rd(d + 4);
    uint32_t addr_hi = ((w0 >> 6) & 0xfu) | ((w0 >> 8) & 0xf0u);
    uint32_t sz = w0 >> 16;
    if (addr_hi || !sz || sz > 0x400 || !guest_bytes(h, addr, sz, 0)) return 0;
    size_t lim = sz < out_sz - 1 ? sz : out_sz - 1;
    size_t i = 0;
    for (; i < lim; ++i) {
        char ch = (char)h->window[addr + i];
        out[i] = ch;
        if (!ch) return 1;
    }
    out[i] = '\0';
    return 1;
}

static int fs_resolve_path(const char *root, const char *guest, char *out, size_t out_sz) {
    size_t rlen = strlen(root);
    if (!rlen || rlen >= out_sz) return 0;
    memcpy(out, root, rlen);
    size_t pos = rlen;
    const char *p = guest;
    while (*p) {
        while (*p == '/') ++p;
        if (!*p) break;
        const char *seg = p;
        while (*p && *p != '/') ++p;
        size_t slen = (size_t)(p - seg);
        if (slen == 1 && seg[0] == '.') continue;
        if (slen == 2 && seg[0] == '.' && seg[1] == '.') return 0;
        if (slen > 255 || pos + 1 + slen >= out_sz) return 0;
        out[pos++] = '/';
        memcpy(out + pos, seg, slen);
        pos += slen;
    }
    out[pos] = '\0';
    return 1;
}

static const char *storage_buffer_error(NxArm32 *h, uint32_t addr, uint32_t len) {
    if (!guest_bytes(h, addr, len, 1)) return "guest-not-writable";
    if (addr < active->tls + 0x100 && (uint64_t)addr + len > active->tls) return "ipc-buffer-overlap";
    return NULL;
}

// Accept one HIPC receive buffer and no other descriptors. Stage reads
// outside the instance lock before committing to guest memory so short
// reads have no side effects and disk I/O does not stall other threads.
static int storage_read(NxArm32 *h, int model, const uint8_t *bdesc, const uint8_t *in) {
    uint64_t bytes = model ? h->mii_bytes : h->romfs_bytes;
    uint32_t capacity = rd(bdesc), addr = rd(bdesc + 4), flags = rd(bdesc + 8);
    uint64_t off = read_u64(in), n = read_u64(in + 8);
    const char *reason = NULL;
    int read_complete = 0, error = 0;
    if (flags != 0 && flags != 1 && flags != 3) reason = "descriptor-flags";
    else if (n > MAX_ROMFS_READ) reason = "read-limit";
    else if (n > capacity) reason = "buffer-capacity";
    else if (off > bytes) reason = "offset-past-end";
    else if (n > bytes - off) reason = "read-past-end";
    if (reason) goto rejected;
    if (!n) return 1;
    uint32_t len = (uint32_t)n;
    reason = storage_buffer_error(h, addr, len);
    if (reason) goto rejected;
    uint8_t *tmp = malloc(len);
    if (!tmp) {
        error = errno;
        reason = "allocation";
        goto rejected;
    }
    int fd = h->romfs_fd;
    pthread_mutex_unlock(&h->lock);
    if (model) {
        memcpy(tmp, h->mii_model + off, len);
        read_complete = 1;
    } else read_complete = read_exact(fd, tmp, len, ROMFS_PREFIX + off, &error);
    pthread_mutex_lock(&h->lock);
    if (!read_complete) reason = error ? "pread" : "short-read";
    else if (h->stopping) reason = "host-stopping";
    else if (h->failure) reason = "host-failure";
    else reason = storage_buffer_error(h, addr, len);
    if (!reason) {
#ifdef NX_ARM32_PREPARED
        a32_guest_write_prepare(h->window + addr, len);
#endif
        memcpy(h->window + addr, tmp, len);
    }
    free(tmp);
    if (reason) goto rejected;
#ifdef NX_ARM32_PREPARED
    if (h->storage_reads++ < 4 || len > MAX_FILE_IO)
        fprintf(stderr, "[a32] IStorage Read ok (%u bytes) offset=%llu\n", len, (unsigned long long)off);
#endif
    return 1;

rejected:
#ifdef NX_ARM32_PREPARED
    fprintf(stderr, "[a32] IStorage Read rejected reason=%s offset=%llu length=%llu capacity=%u "
            "flags=0x%08x guest=0x%08x romfs_bytes=%llu limit=%u read_complete=%d errno=%d\n",
            reason, (unsigned long long)off, (unsigned long long)n, capacity, flags, addr,
            (unsigned long long)bytes, (unsigned)MAX_ROMFS_READ, read_complete, error);
#endif
    return 0;
}

static int fs_file_read(NxArm32 *h, FsObj *obj, const uint8_t *bdesc, const uint8_t *in,
                        uint32_t *res_out, uint64_t *got_out) {
    uint32_t cap = rd(bdesc), addr = rd(bdesc + 4), flags = rd(bdesc + 8);
    int64_t off = (int64_t)read_u64(in + 8);
    uint64_t n = read_u64(in + 16);
    if ((flags != 0 && flags != 1 && flags != 3) || off < 0 || n > MAX_FILE_IO || n > cap)
        return 0;
    if (!(obj->mode & 1)) { *res_out = RES_FS_TARGET_LOCKED; *got_out = 0; return 1; }
    if (!n) { *res_out = 0; *got_out = 0; return 1; }
    uint32_t len = (uint32_t)n;
    if (!guest_bytes(h, addr, len, 1) ||
        (addr < active->tls + 0x100 && (uint64_t)addr + len > active->tls)) return 0;
    uint8_t *tmp = malloc(len);
    if (!tmp) return 0;
    int fd = dup(obj->fd);
    if (fd < 0) { free(tmp); *res_out = fs_errno_to_result(errno); *got_out = 0; return 1; }
    pthread_mutex_unlock(&h->lock);
    uint64_t got = 0;
    int err = 0;
    while (got < len) {
        ssize_t r = pread(fd, tmp + got, len - (size_t)got, (off_t)(off + (int64_t)got));
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) { err = errno; break; }
        if (r == 0) break;
        got += (uint64_t)r;
    }
    close(fd);
    pthread_mutex_lock(&h->lock);
    if (err) {
        free(tmp);
        *res_out = fs_errno_to_result(err);
        *got_out = 0;
        return 1;
    }
    if (got) {
        if (h->stopping || h->failure || !guest_bytes(h, addr, (uint32_t)got, 1) ||
            (addr < active->tls + 0x100 && (uint64_t)addr + got > active->tls)) {
            free(tmp);
            return 0;
        }
#ifdef NX_ARM32_PREPARED
        a32_guest_write_prepare(h->window + addr, (uint32_t)got);
#endif
        memcpy(h->window + addr, tmp, (size_t)got);
    }
    free(tmp);
    *res_out = 0;
    *got_out = got;
    return 1;
}

static int fs_file_write(NxArm32 *h, FsObj *obj, const uint8_t *adesc, const uint8_t *in,
                         uint32_t *res_out) {
    uint32_t cap = rd(adesc), addr = rd(adesc + 4), flags = rd(adesc + 8);
    uint32_t opt = rd(in);
    int64_t off = (int64_t)read_u64(in + 8);
    uint64_t n = read_u64(in + 16);
    if ((flags != 0 && flags != 1 && flags != 3) || off < 0 || n > MAX_FILE_IO || n > cap)
        return 0;
    if (obj->ro || !(obj->mode & 2)) { *res_out = RES_FS_TARGET_LOCKED; return 1; }
    if ((uint64_t)off > FS_MAX_SAVE_FILE || n > FS_MAX_SAVE_FILE - (uint64_t)off) {
        *res_out = RES_FS_NO_SPACE;
        return 1;
    }
    if (!n) { *res_out = 0; return 1; }
    uint32_t len = (uint32_t)n;
    if (!guest_bytes(h, addr, len, 0)) return 0;
    uint8_t *tmp = malloc(len);
    if (!tmp) return 0;
    memcpy(tmp, h->window + addr, len);
    int fd = dup(obj->fd);
    if (fd < 0) { free(tmp); *res_out = fs_errno_to_result(errno); return 1; }
    pthread_mutex_unlock(&h->lock);
    uint64_t done = 0;
    int err = 0;
    while (done < len) {
        ssize_t w = pwrite(fd, tmp + done, len - (size_t)done, (off_t)(off + (int64_t)done));
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { err = w < 0 ? errno : EIO; break; }
        done += (uint64_t)w;
    }
    if (!err && (opt & 1)) fsync(fd);
    close(fd);
    free(tmp);
    pthread_mutex_lock(&h->lock);
    *res_out = err ? fs_errno_to_result(err) : 0;
    return 1;
}

static int fs_dir_read(NxArm32 *h, FsObj *obj, const uint8_t *bdesc,
                       uint32_t *res_out, uint64_t *count_out) {
    uint32_t cap = rd(bdesc), addr = rd(bdesc + 4), flags = rd(bdesc + 8);
    if (flags != 0 && flags != 1 && flags != 3) return 0;
    uint32_t max_ents = cap / FS_DIR_ENTRY_BYTES;
    if (!max_ents) { *res_out = 0; *count_out = 0; return 1; }
    uint32_t bytes = max_ents * FS_DIR_ENTRY_BYTES;
    if (!guest_bytes(h, addr, bytes, 1) ||
        (addr < active->tls + 0x100 && (uint64_t)addr + bytes > active->tls)) return 0;
    uint8_t *buf = calloc(max_ents, FS_DIR_ENTRY_BYTES);
    if (!buf) return 0;
    uint64_t n = 0;
    struct dirent *e;
    while (n < max_ents && obj->dir && (e = readdir(obj->dir))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char full[1024];
        if (snprintf(full, sizeof full, "%s/%s", obj->path, e->d_name) >= (int)sizeof full) continue;
        struct stat st;
        if (lstat(full, &st)) continue;
        int isdir = S_ISDIR(st.st_mode);
        if (!(obj->mode & (isdir ? 1 : 2))) continue;
        size_t nlen = strlen(e->d_name);
        if (nlen >= 0x301) continue;
        uint8_t *ent = buf + n * FS_DIR_ENTRY_BYTES;
        memcpy(ent, e->d_name, nlen + 1);
        ent[0x304] = isdir ? 0 : 1;
        uint64_t fsz = isdir ? 0 : (uint64_t)st.st_size;
        memcpy(ent + 0x308, &fsz, sizeof fsz);
        ++n;
    }
    if (n) {
#ifdef NX_ARM32_PREPARED
        a32_guest_write_prepare(h->window + addr, (uint32_t)(n * FS_DIR_ENTRY_BYTES));
#endif
        memcpy(h->window + addr, buf, (size_t)(n * FS_DIR_ENTRY_BYTES));
    }
    free(buf);
    *res_out = 0;
    *count_out = n;
    return 1;
}

static uint64_t fs_dir_count(const FsObj *obj) {
    DIR *d = opendir(obj->path);
    if (!d) return 0;
    uint64_t n = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char full[1024];
        if (snprintf(full, sizeof full, "%s/%s", obj->path, e->d_name) >= (int)sizeof full) continue;
        struct stat st;
        if (lstat(full, &st)) continue;
        int isdir = S_ISDIR(st.st_mode);
        if (obj->mode & (isdir ? 1 : 2)) ++n;
    }
    closedir(d);
    return n;
}

static int fs_dispatch_filesystem(NxArm32 *h, FsProxy *fs, FsObj *obj, uint32_t cmd,
                                  const uint8_t *msg, unsigned x_off, unsigned x_cnt,
                                  unsigned a_cnt, unsigned b_cnt, const uint8_t *in,
                                  unsigned in_bytes, uint32_t *reply, uint32_t *returned) {
    if (a_cnt || b_cnt) return 0;
    char gpath[0x302], hpath[1024];
    switch (cmd) {
    case 0: { // CreateFile(X[0]=path, u32 mode, u64 size)
        if (x_cnt != 1 || in_bytes < 16 || !fs_read_x_path(h, msg, x_off, 0, gpath, sizeof gpath))
            return 0;
        if (!fs_resolve_path(obj->path, gpath, hpath, sizeof hpath)) { reply[6] = RES_FS_INVALID_PATH; return 1; }
        uint64_t sz = read_u64(in + 8);
        if (obj->ro) { reply[6] = RES_FS_TARGET_LOCKED; return 1; }
        if (sz > FS_MAX_SAVE_FILE) { reply[6] = RES_FS_NO_SPACE; return 1; }
        int fd = open(hpath, O_CREAT | O_EXCL | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd < 0) { reply[6] = fs_errno_to_result(errno); return 1; }
        if (sz > 0 && ftruncate(fd, (off_t)sz)) {
            int e = errno; close(fd); unlink(hpath); reply[6] = fs_errno_to_result(e); return 1;
        }
        close(fd);
        return 1;
    }
    case 1: // DeleteFile(X[0]=path)
    case 2: // CreateDirectory(X[0]=path)
    case 3: // DeleteDirectory(X[0]=path)
    case 4: // DeleteDirectoryRecursively(X[0]=path)
    case 13: { // CleanDirectoryRecursively(X[0]=path)
        if (x_cnt != 1 || !fs_read_x_path(h, msg, x_off, 0, gpath, sizeof gpath)) return 0;
        if (!fs_resolve_path(obj->path, gpath, hpath, sizeof hpath)) { reply[6] = RES_FS_INVALID_PATH; return 1; }
        if (obj->ro) { reply[6] = RES_FS_TARGET_LOCKED; return 1; }
        int is_root = !strcmp(hpath, obj->path);
        int rc = 0;
        if (cmd == 1) rc = is_root ? (errno = EACCES, -1) : unlink(hpath);
        else if (cmd == 2) rc = is_root ? (errno = EEXIST, -1) : mkdir(hpath, 0700);
        else if (cmd == 3) rc = is_root ? (errno = EACCES, -1) : rmdir(hpath);
        else if (cmd == 4) rc = is_root ? (errno = EACCES, -1) : (rm_children(hpath, 0) ? -1 : rmdir(hpath));
        else rc = rm_children(hpath, 0);
        if (rc) reply[6] = fs_errno_to_result(errno);
        return 1;
    }
    case 5: // RenameFile(X[0]=old, X[1]=new)
    case 6: { // RenameDirectory(X[0]=old, X[1]=new)
        char gnew[0x302], hnew[1024];
        if (x_cnt != 2 || !fs_read_x_path(h, msg, x_off, 0, gpath, sizeof gpath) ||
            !fs_read_x_path(h, msg, x_off, 1, gnew, sizeof gnew)) return 0;
        if (!fs_resolve_path(obj->path, gpath, hpath, sizeof hpath) ||
            !fs_resolve_path(obj->path, gnew, hnew, sizeof hnew)) { reply[6] = RES_FS_INVALID_PATH; return 1; }
        if (obj->ro || !strcmp(hpath, obj->path) || !strcmp(hnew, obj->path)) {
            reply[6] = RES_FS_TARGET_LOCKED; return 1;
        }
        struct stat st;
        if (!lstat(hnew, &st)) { reply[6] = RES_FS_PATH_EXISTS; return 1; }
        if (rename(hpath, hnew)) reply[6] = fs_errno_to_result(errno);
        return 1;
    }
    case 7: { // GetEntryType(X[0]=path) -> u32 (0=Dir, 1=File)
        if (x_cnt != 1 || !fs_read_x_path(h, msg, x_off, 0, gpath, sizeof gpath)) return 0;
        if (!fs_resolve_path(obj->path, gpath, hpath, sizeof hpath)) { reply[6] = RES_FS_INVALID_PATH; return 1; }
        struct stat st;
        if (lstat(hpath, &st)) { reply[6] = fs_errno_to_result(errno); return 1; }
        reply[1] = 9;
        reply[8] = S_ISDIR(st.st_mode) ? 0u : 1u;
        return 1;
    }
    case 8: { // OpenFile(X[0]=path, u32 mode) -> IFile
        if (x_cnt != 1 || in_bytes < 4 || !fs_read_x_path(h, msg, x_off, 0, gpath, sizeof gpath))
            return 0;
        if (!fs_resolve_path(obj->path, gpath, hpath, sizeof hpath)) { reply[6] = RES_FS_INVALID_PATH; return 1; }
        uint32_t mode = rd(in);
        if (!mode || (mode & ~7u)) { reply[6] = RES_FS_INVALID_ARG; return 1; }
        if (obj->ro && (mode & 6u)) { reply[6] = RES_FS_TARGET_LOCKED; return 1; }
        struct stat st;
        if (lstat(hpath, &st)) { reply[6] = fs_errno_to_result(errno); return 1; }
        if (S_ISDIR(st.st_mode)) { reply[6] = RES_FS_PATH_NOT_FOUND; return 1; }
        int flags = ((mode & 2u) ? ((mode & 1u) ? O_RDWR : O_WRONLY) : O_RDONLY) | O_NOFOLLOW | O_CLOEXEC;
        int fd = open(hpath, flags);
        if (fd < 0) { reply[6] = fs_errno_to_result(errno); return 1; }
        FsObj *fobj = fs_obj_alloc(fs, FS_OBJ_FILE);
        if (!fobj) { close(fd); reply[6] = NO_RESOURCES; return 1; }
        fobj->fd = fd;
        fobj->mode = (int)mode;
        fobj->ro = obj->ro;
        *returned = fobj->id;
        reply[1] = 9;
        reply[8] = *returned;
        return 1;
    }
    case 9: { // OpenDirectory(X[0]=path, u32 mode) -> IDirectory
        if (x_cnt != 1 || in_bytes < 4 || !fs_read_x_path(h, msg, x_off, 0, gpath, sizeof gpath))
            return 0;
        if (!fs_resolve_path(obj->path, gpath, hpath, sizeof hpath)) { reply[6] = RES_FS_INVALID_PATH; return 1; }
        uint32_t mode = rd(in);
        if (!mode || (mode & ~3u)) { reply[6] = RES_FS_INVALID_ARG; return 1; }
        DIR *d = opendir(hpath);
        if (!d) { reply[6] = fs_errno_to_result(errno); return 1; }
        FsObj *dobj = fs_obj_alloc(fs, FS_OBJ_DIR);
        if (!dobj || strlen(hpath) >= sizeof dobj->path) {
            closedir(d);
            if (dobj) fs_obj_close(dobj);
            reply[6] = NO_RESOURCES;
            return 1;
        }
        dobj->dir = d;
        dobj->mode = (int)mode;
        snprintf(dobj->path, sizeof dobj->path, "%s", hpath);
        *returned = dobj->id;
        reply[1] = 9;
        reply[8] = *returned;
        return 1;
    }
    case 10: // Commit()
        if (x_cnt) return 0;
#ifdef NX_ARM32_PREPARED
        fprintf(stderr, "[a32] IFileSystem Commit ok\n");
#endif
        return 1;
    case 11: // GetFreeSpaceSize(X[0]=path) -> u64
    case 12: { // GetTotalSpaceSize(X[0]=path) -> u64
        if (x_cnt != 1 || !fs_read_x_path(h, msg, x_off, 0, gpath, sizeof gpath)) return 0;
        uint64_t space = cmd == 11 ? (64ull << 20) : (128ull << 20);
        reply[1] = 10;
        reply[8] = (uint32_t)space;
        reply[9] = (uint32_t)(space >> 32);
        return 1;
    }
    case 14: { // GetFileTimeStampRaw(X[0]=path) -> 32 bytes
        if (x_cnt != 1 || !fs_read_x_path(h, msg, x_off, 0, gpath, sizeof gpath)) return 0;
        if (!fs_resolve_path(obj->path, gpath, hpath, sizeof hpath)) { reply[6] = RES_FS_INVALID_PATH; return 1; }
        struct stat st;
        if (lstat(hpath, &st)) { reply[6] = fs_errno_to_result(errno); return 1; }
        uint64_t m = (uint64_t)st.st_mtime, a = (uint64_t)st.st_atime;
        reply[1] = 16;
        reply[8] = (uint32_t)m; reply[9] = (uint32_t)(m >> 32);
        reply[10] = (uint32_t)m; reply[11] = (uint32_t)(m >> 32);
        reply[12] = (uint32_t)a; reply[13] = (uint32_t)(a >> 32);
        reply[14] = 1; reply[15] = 0;
        return 1;
    }
    default:
#ifdef NX_ARM32_PREPARED
        fprintf(stderr, "[a32] IFileSystem unsupported command %u x %u in %u\n", cmd, x_cnt, in_bytes);
#endif
        return 0;
    }
}

static int fs_dispatch_file(NxArm32 *h, FsObj *obj, uint32_t cmd, const uint8_t *msg,
                            unsigned a_off, unsigned a_cnt, unsigned b_off, unsigned b_cnt,
                            unsigned x_cnt, const uint8_t *in, unsigned in_bytes, uint32_t *reply) {
    if (x_cnt) return 0;
    switch (cmd) {
    case 0: { // Read(B[0], u32 opt, s64 off, u64 size) -> u64 got
        if (a_cnt || b_cnt != 1 || in_bytes < 24) return 0;
        uint32_t res = 0;
        uint64_t got = 0;
        if (!fs_file_read(h, obj, msg + b_off, in, &res, &got)) return 0;
        reply[6] = res;
        if (!res) {
            reply[1] = 10;
            reply[8] = (uint32_t)got;
            reply[9] = (uint32_t)(got >> 32);
        }
        return 1;
    }
    case 1: { // Write(A[0], u32 opt, s64 off, u64 size)
        if (a_cnt != 1 || b_cnt || in_bytes < 24) return 0;
        uint32_t res = 0;
        if (!fs_file_write(h, obj, msg + a_off, in, &res)) return 0;
        reply[6] = res;
        return 1;
    }
    case 2: // Flush()
        if (a_cnt || b_cnt) return 0;
        if (fsync(obj->fd)) reply[6] = fs_errno_to_result(errno);
        return 1;
    case 3: { // SetSize(s64 size)
        if (a_cnt || b_cnt || in_bytes < 8) return 0;
        int64_t sz = (int64_t)read_u64(in);
        if (sz < 0) { reply[6] = RES_FS_INVALID_ARG; return 1; }
        if (obj->ro || !(obj->mode & 2)) { reply[6] = RES_FS_TARGET_LOCKED; return 1; }
        if ((uint64_t)sz > FS_MAX_SAVE_FILE) { reply[6] = RES_FS_NO_SPACE; return 1; }
        if (ftruncate(obj->fd, (off_t)sz)) reply[6] = fs_errno_to_result(errno);
        return 1;
    }
    case 4: { // GetSize() -> s64 size
        if (a_cnt || b_cnt) return 0;
        struct stat st;
        if (fstat(obj->fd, &st)) { reply[6] = fs_errno_to_result(errno); return 1; }
        uint64_t sz = (uint64_t)st.st_size;
        reply[1] = 10;
        reply[8] = (uint32_t)sz;
        reply[9] = (uint32_t)(sz >> 32);
        return 1;
    }
    case 5: // OperateRange() -> QueryRangeInfo (0x40 zero bytes)
        if (a_cnt || b_cnt) return 0;
        reply[1] = 24;
        return 1;
    default:
#ifdef NX_ARM32_PREPARED
        fprintf(stderr, "[a32] IFile unsupported command %u a %u b %u in %u\n", cmd, a_cnt, b_cnt, in_bytes);
#endif
        return 0;
    }
}

static int fs_dispatch_dir(NxArm32 *h, FsObj *obj, uint32_t cmd, const uint8_t *msg,
                           unsigned a_cnt, unsigned b_off, unsigned b_cnt, unsigned x_cnt,
                           uint32_t *reply) {
    if (x_cnt || a_cnt) return 0;
    switch (cmd) {
    case 0: { // Read(B[0]) -> s64 count
        if (b_cnt != 1) return 0;
        uint32_t res = 0;
        uint64_t count = 0;
        if (!fs_dir_read(h, obj, msg + b_off, &res, &count)) return 0;
        reply[6] = res;
        if (!res) {
            reply[1] = 10;
            reply[8] = (uint32_t)count;
            reply[9] = (uint32_t)(count >> 32);
        }
        return 1;
    }
    case 1: { // GetEntryCount() -> s64 count
        if (b_cnt) return 0;
        uint64_t count = fs_dir_count(obj);
        reply[1] = 10;
        reply[8] = (uint32_t)count;
        reply[9] = (uint32_t)(count >> 32);
        return 1;
    }
    default:
#ifdef NX_ARM32_PREPARED
        fprintf(stderr, "[a32] IDirectory unsupported command %u b %u\n", cmd, b_cnt);
#endif
        return 0;
    }
}

static uint32_t audio_open_session(NxArm32 *h, AudioSession *shared, AudioObject root, uint32_t *handle);
static int audio_request(NxArm32 *h, SmSession *s, uint32_t *r, const uint8_t *msg);
static void audio_release(NxArm32 *h, SmSession *s);
static void audio_memory_change(NxArm32 *h, unsigned id, const uint32_t *r);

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
    uint32_t word0 = rd(msg), meta = rd(msg + 4), words = meta & 0x3ff;
    if (word0 == 2 && !meta) {
        if (s->audio) audio_release(h, s);
        s->closed = 1; // HIPC Close. CloseHandle still releases the slot.
        r[0] = 0xf601;
        return 1;
    }
    if (s->audio) return audio_request(h, s, r, msg);
    uint32_t type = word0 & 0xffffu;
    unsigned x_cnt = (word0 >> 16) & 0xfu;
    unsigned a_cnt = (word0 >> 20) & 0xfu;
    unsigned b_cnt = (word0 >> 24) & 0xfu;
    unsigned w_cnt = (word0 >> 28) & 0xfu;
    int pid = (int)(meta >> 31);
    int control = type == 5 || type == 7;
    FsProxy *fs = s->fs;
    int domain = fs && fs->domain && !control;
    // Buffers are legal only on domain fsp-srv requests (IStorage / IFileSystem / IFile / IDirectory).
    if ((x_cnt || a_cnt || b_cnt || w_cnt) && (!domain || pid || w_cnt || x_cnt > 2 || a_cnt > 1 || b_cnt > 1)) {
#ifdef NX_ARM32_PREPARED
        fprintf(stderr, "[a32] %s unsupported HIPC desc x=%u a=%u b=%u w=%u type %u words %u pid %d\n",
                label, x_cnt, a_cnt, b_cnt, w_cnt, type, words, pid);
#endif
        return 0;
    }
    unsigned off = 8;
    if (pid) {
        if (rd(msg + off) != 1) return 0;
        off += 12;
    }
    unsigned x_off = off; off += x_cnt * 8u;
    unsigned a_off = off; off += a_cnt * 12u;
    unsigned b_off = off; off += b_cnt * 12u;
    unsigned raw = off, cm = (raw + 15u) & ~15u;
    if ((type != 4 && type != 6 && type != 5 && type != 7) ||
        (meta & 0x7ffffc00u) || words < 8 || raw + words * 4u > sizeof msg) {
#ifdef NX_ARM32_PREPARED
        fprintf(stderr, "[a32] %s unsupported HIPC type %u words %u pid %d\n",
                label, type, words, pid);
#endif
        return 0;
    }
    FsObj *obj = NULL;
    uint32_t returned = 0;
    unsigned in_bytes = 0;
    if (domain) {
        uint32_t header = rd(msg + cm), object = rd(msg + cm + 4);
        if (object > 1) obj = fs_obj_find(fs, object);
        if (!obj && (object != 1 || fs->released || x_cnt || a_cnt || b_cnt)) return 0;
        if (header == 2 && !pid && !x_cnt && !a_cnt && !b_cnt && words == 8) {
            if (obj) fs_obj_close(obj);
            else fs->released = 1;
            memset(tls, 0, 8);
            r[0] = 0;
            return 1;
        }
        uint32_t dlen = header >> 16;
        if (words < 12 || (header & 0xffff) != 1 || dlen != (words - 8) * 4u || dlen < 16)
            return 0;
        in_bytes = dlen - 16;
        cm += 16;
        words -= 4;
    }
    if (rd(msg + cm) != 0x49434653 || rd(msg + cm + 4) > 1) return 0;
    uint32_t cmd = rd(msg + cm + 8), version = rd(msg + cm + 4);
    uint32_t reply[40] = {0, 8, 0, 0, 0x4f434653, version, 0, 0}; // SFCO
    // Special header and one moved handle add two words before the raw
    // data. The aligned CMIF header stays at byte 16 in both layouts.
    unsigned data = 8;
    static const uint8_t lm_name[8] = {'l', 'm'};
    int get = s->kind == SERVICE_MANAGER && s->registered && !control && cmd == 1 &&
              !pid && words == 10;
    int get_lm = get && !memcmp(msg + cm + 16, lm_name, sizeof lm_name);
    int get_fs = get && !memcmp(msg + cm + 16, "fsp-srv", 8);
    int get_audio = get && !memcmp(msg + cm + 16, "audren:u", 8);
#ifdef NX_ARM32_PREPARED
    int get_audout = get && !memcmp(msg + cm + 16, "audout:u", 8);
#else
    int get_audout = 0;
#endif
    int clone_fs = fs && !fs->released && control && !pid &&
                   ((cmd == 2 && words == 8) || (cmd == 4 && words == 9));
    int open_logger = s->kind == LOG_SERVICE && !control && cmd == 0 && pid && words == 10;
    if (obj) {
        if (obj->kind == FS_OBJ_STORAGE) {
            if (b_cnt == 1 && !x_cnt && !a_cnt && !cmd && words == 12) {
                if (!storage_read(h, obj->mode, msg + b_off, msg + cm + 16)) return 0;
            } else if (!pid && !x_cnt && !a_cnt && !b_cnt && cmd == 4 && words == 8) {
                reply[1] = 10;
                uint64_t size = obj->mode ? h->mii_bytes : h->romfs_bytes;
                reply[8] = (uint32_t)size;
                reply[9] = (uint32_t)(size >> 32);
#ifdef NX_ARM32_PREPARED
                fprintf(stderr, "[a32] IStorage GetSize ok\n");
#endif
            } else {
#ifdef NX_ARM32_PREPARED
                fprintf(stderr, "[a32] IStorage unsupported command %u\n", cmd);
#endif
                return 0;
            }
        } else if (obj->kind == FS_OBJ_FILESYSTEM) {
            if (!fs_dispatch_filesystem(h, fs, obj, cmd, msg, x_off, x_cnt, a_cnt, b_cnt,
                                        msg + cm + 16, in_bytes, reply, &returned))
                return 0;
        } else if (obj->kind == FS_OBJ_FILE) {
            if (!fs_dispatch_file(h, obj, cmd, msg, a_off, a_cnt, b_off, b_cnt, x_cnt,
                                  msg + cm + 16, in_bytes, reply))
                return 0;
        } else if (obj->kind == FS_OBJ_DIR) {
            if (!fs_dispatch_dir(h, obj, cmd, msg, a_cnt, b_off, b_cnt, x_cnt, reply))
                return 0;
        } else {
            return 0;
        }
    } else if (domain && fs->initialized && !pid && ((cmd == 200 && words == 8 && h->romfs_bytes) ||
            (cmd == 202 && words == 12 && read_u64(msg + cm + 24) == 0x0100000000000802ull))) {
        // OpenDataStorageByDataId: only the host's built-in MiiModel.
        if (cmd == 202 && !h->mii_model) {
            h->mii_model = mii_romfs(&h->mii_bytes);
            if (!h->mii_model) { r[0] = NO_RESOURCES; return 1; }
        }
        FsObj *so = fs_obj_alloc(fs, FS_OBJ_STORAGE);
        if (!so) { r[0] = NO_RESOURCES; return 1; }
        so->mode = cmd == 202;
        returned = so->id;
        reply[1] = 9;
        reply[8] = returned;
#ifdef NX_ARM32_PREPARED
        fprintf(stderr, "[a32] fsp-srv %s ok\n", so->mode ? "MiiModel" : "OpenDataStorageByCurrentProcess");
#endif
    } else if (domain && fs->initialized && !pid && (cmd == 51 || cmd == 52 || cmd == 53) &&
               in_bytes >= 72) {
        uint64_t app_id = read_u64(msg + cm + 16 + 0x08);
        if (cmd == 53 && app_id && app_id != h->title) {
            // Read-only mount of another application's save (e.g. demo save transfer): not found.
            reply[6] = 0x0007d402u;
#ifdef NX_ARM32_PREPARED
            fprintf(stderr, "[a32] fsp-srv OpenReadOnlySaveDataFileSystem other app 0x%016llx -> TargetNotFound\n",
                    (unsigned long long)app_id);
#endif
        } else {
            const char *base = h->save_dir[0] ? h->save_dir : getenv("DM_SAVE");
            if (!base || !base[0]) return 0;
            uint8_t stype = msg[cm + 16 + 0x28];
            const char *suffix = stype == 1 ? "" : stype == 3 ? "_device" : stype == 4 ? "_tmp" :
                                 stype == 5 ? "_cache" : stype == 2 ? "_bcat" :
                                 stype == 0 ? "_sys" : "_other";
            char root_path[512];
            if (snprintf(root_path, sizeof root_path, "%s%s", base, suffix) >= (int)sizeof root_path ||
                !mkdir_p(root_path)) {
                reply[6] = fs_errno_to_result(errno);
            } else {
                FsObj *fso = fs_obj_alloc(fs, FS_OBJ_FILESYSTEM);
                if (!fso) { r[0] = NO_RESOURCES; return 1; }
                fso->ro = cmd == 53;
                snprintf(fso->path, sizeof fso->path, "%s", root_path);
                returned = fso->id;
                reply[1] = 9;
                reply[8] = returned;
#ifdef NX_ARM32_PREPARED
                fprintf(stderr, "[a32] fsp-srv OpenSaveDataFileSystem cmd %u type %u -> %s (id=%u)\n",
                        cmd, stype, root_path, returned);
#endif
            }
        }
    } else if (get_lm || open_logger || get_fs || clone_fs || get_audio || get_audout) {
        SessionKind kind = get_lm ? LOG_SERVICE : open_logger ? LOGGER : FS_PROXY;
        uint32_t result = get_audio || get_audout
            ? audio_open_session(h, NULL, (AudioObject){.kind = get_audout ? AUDIO_OUT_MANAGER : AUDIO_MANAGER}, &reply[3])
            : new_session(h, kind, fs, &reply[3]);
        if (result) { r[0] = result; return 1; }
        reply[1] |= 0x80000000u;
        reply[2] = 1u << 5; // move count 1, no copies or PID
        data = 16;
#ifdef NX_ARM32_PREPARED
        fprintf(stderr, "[a32] %s ok\n", get_audio ? "sm GetService audren:u" : get_audout ? "sm GetService audout:u" :
                get_fs ? "sm GetService fsp-srv" :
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
        reply[1] = 9;
        reply[8] = fs ? 0xC00u : 0u; // fsp-srv pointer buffer size for X-descriptor paths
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
        unsigned out_words = (reply[1] & 0x3ffu) - 4u;
        memmove(reply + 8, reply + 4, out_words * sizeof *reply);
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

// UnmapMemory of a stack whose thread has exited but whose handle is still open: nn::os
// unmaps an alias stack before it closes the thread's handle, so reclaim has not let the
// mapping go yet. Undo the move once the worker is done; the worker keeps no stack after it.
// Refusing it left the heap pages behind the stack inaccessible, and the game wrote into them
// when it used that heap again (Pikmin 3 Deluxe, after its opening movie's threads exited).
static void release_exited_stack(NxArm32 *h, uint32_t dst, uint32_t src, uint32_t size) {
    for (unsigned i = 0; i < WORKERS; ++i) {
        Worker *w = &h->workers[i];
        GuestThread *t = &w->thread;
        A32Move *v = t->mapped_stack;
        if (w->state == EMPTY || !v || v->dst != dst || v->src != src || v->size != size || !t->exited) continue;
        while (w->state == STARTED && !t->complete) pthread_cond_wait(&h->changed, &h->lock);
        if (w->state == STARTED) {
            if (pthread_join(w->native, NULL)) return;
            w->state = JOINED;
        }
        v->in_use = 0;
        t->mapped_stack = NULL;
        t->external_stack = 1; // reclaim leaves the (now unmapped) stack alone
        fprintf(stderr, "[a32] UnmapMemory 0x%x: the stack of exited thread 0x%x released before its handle closed\n", dst, t->handle);
        return;
    }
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
#ifdef NX_ARM32_PREPARED
    // Allow heap growth and stack map/unmap while worker threads are active.
    if (id == 1 && r[1] < h->memory.heap && !exclusive_memory(h)) return BAD_STATE;
#else
    if (!exclusive_memory(h)) return BAD_STATE;
#endif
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
    if (id == 5) release_exited_stack(h, r[0], r[1], r[2]);
    // The audio render thread reads queued wave buffers without this lock.
    audio_memory_change(h, id, r);
    uint32_t status = a32_mem_change(&h->memory, id, r);
    if (status && (id == 4 || id == 5))
        fprintf(stderr, "[a32] %sMapMemory dst 0x%x src 0x%x size 0x%x -> 0x%x\n", id == 5 ? "Un" : "", r[0], r[1], r[2], status);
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
    // CreateTransferMemory runs under gfx_lock -> lock and rejects NVN pool
    // overlap, so audio/service worker threads may pin heap pages concurrently.
#ifdef NX_ARM32_PREPARED
    if (perm != 3 && a32_pool_overlaps(&h->bindings, addr, bytes)) return BAD_STATE;
#endif
    for (unsigned i = 0; i < TRANSFERS; ++i) {
        Transfer *v = &h->transfer[i];
        if (v->refs) continue;
        uint32_t rc = a32_mem_pin(&h->memory, addr, bytes, perm);
        if (h->memory.failed) fail_locked(h, "ARM32 transfer protection failure");
        if (rc) return rc;
        *out = object_handle(h);
        *v = (Transfer){*out, addr, bytes, 1};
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

enum { VSYNC_NS = 1000000000 / 60, AUDIO_FRAME_NS = 5000000 };

#ifdef NX_ARM32_PREPARED
static uint32_t change_event(NxArm32 *h, uint32_t id, uint32_t handle);
// Mirror PN's hle_bind_system_event without calling the A64 guest_sym
// path. Keep the outer CPU (including its host return frame) intact.
// The nested SVC uses the same active thread, escape target and TLS.
static uint32_t sdk_event_call(const arm32_ctx_t *outer, uint32_t pc, uint32_t ev_addr, uint32_t clear) {
    arm32_ctx_t nested = *outer;
    nested.r[0] = ev_addr;
    nested.r[1] = clear; // 0 = manual-clear, 1 = auto-clear
    nested.r[2] = 1; // inter-process event
    nested.r[3] = 0;
    nested.r[14] = ARM32_RETURN_SENTINEL;
    arm32_enter(&nested, pc);
    return nested.r[0];
}

static void bind_vsync(NxArm32 *h, arm32_ctx_t *c) {
    uint32_t addr = c->r[0], sp = c->r[13];
    if (c != &active->cpu || (sp & 7) || (active->stack_bytes && (sp > active->stack_top ||
        active->stack_top - sp >= active->stack_bytes)))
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
    uint32_t result = sdk_event_call(c, h->create_system_event, addr, 1);
    uint32_t writer = result ? 0 : sdk_event_call(c, h->event_writer, addr, 0);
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

static void bind_hid_event(NxArm32 *h, arm32_ctx_t *c) {
    uint32_t id_addr = c->r[0], ev_addr = c->r[1], clear = c->r[2] ? 1u : 0u;
    uint32_t sp = c->r[13];
    if ((sp & 7) || (active->stack_bytes && (sp > active->stack_top ||
        active->stack_top - sp >= active->stack_bytes)))
        stop("invalid ARM32 hid event context");
    if (!valid_entry(h, h->create_system_event) || !valid_entry(h, h->event_writer))
        stop("missing ARM32 SDK system event helper");
    uint32_t npad_id = 0;
    pthread_mutex_lock(&h->lock);
    int ok_id = guest_bytes(h, id_addr, 4, 0);
    if (ok_id) npad_id = rd(h->window + id_addr);
    pthread_mutex_unlock(&h->lock);
    if (!ok_id) stop("invalid ARM32 hid event id");
    uint32_t result = sdk_event_call(c, h->create_system_event, ev_addr, clear);
    uint32_t writer = result ? 0 : sdk_event_call(c, h->event_writer, ev_addr, 0);
    if (!result && writer) {
        uint32_t (*get_style)(const uint32_t *) =
            (uint32_t (*)(const uint32_t *))a32_find_host("_ZN2nn3hid15GetNpadStyleSetERKj");
        int connected = get_style ? get_style(&npad_id) != 0 : (npad_id == 0 || npad_id == 0x20);
        if (connected) {
            pthread_mutex_lock(&h->lock);
            change_event(h, 0x11, writer);
            pthread_mutex_unlock(&h->lock);
        }
    }
    fprintf(stderr, "[a32] hid::BindNpadStyleSetUpdateEvent id 0x%x result 0x%x\n", npad_id, result);
}

static void bind_oe_msg_event(NxArm32 *h, arm32_ctx_t *c) {
    uint32_t sp = c->r[13];
    if ((sp & 7) || (active->stack_bytes && (sp > active->stack_top ||
        active->stack_top - sp >= active->stack_bytes)))
        stop("invalid ARM32 oe event context");
    if (!valid_entry(h, h->create_system_event))
        stop("missing ARM32 SDK system event helper");
    pthread_mutex_lock(&h->lock);
    uint32_t ev_addr = h->oe_msg_ev;
    pthread_mutex_unlock(&h->lock);
    if (!ev_addr) {
        ev_addr = ARM32_AUX_START + 0x100u;
        uint32_t res = sdk_event_call(c, h->create_system_event, ev_addr, 1);
        if (res) stop("cannot create ARM32 oe notification event");
        pthread_mutex_lock(&h->lock);
        h->oe_msg_ev = ev_addr;
        pthread_mutex_unlock(&h->lock);
        fprintf(stderr, "[a32] oe::GetNotificationMessageEvent ok\n");
    }
    c->r[0] = ev_addr;
}

static void bind_sys_event(NxArm32 *h, arm32_ctx_t *c, uint32_t ev_addr, int signal, int ret_res) {
    uint32_t sp = c->r[13];
    if ((sp & 7) || (active->stack_bytes && (sp > active->stack_top ||
        active->stack_top - sp >= active->stack_bytes)))
        stop("invalid ARM32 system event context");
    if (!valid_entry(h, h->create_system_event) || (signal && !valid_entry(h, h->event_writer)))
        stop("missing ARM32 SDK system event helper");
    uint32_t result = sdk_event_call(c, h->create_system_event, ev_addr, 0);
    if (!result && signal) {
        uint32_t writer = sdk_event_call(c, h->event_writer, ev_addr, 0);
        if (writer) {
            pthread_mutex_lock(&h->lock);
            change_event(h, 0x11, writer);
            pthread_mutex_unlock(&h->lock);
        }
    }
    if (ret_res) c->r[0] = result;
}
#endif

// No detached timer can outlive this instance. Materialize elapsed ticks
// on waits and resets. A delayed consumer sees one signal, never a burst.
static void refresh_tick(GuestEvent *e, uint64_t now) {
    if (!e->next_tick || now < e->next_tick) return;
    uint64_t period = e->renderer ? AUDIO_FRAME_NS : VSYNC_NS;
    e->next_tick += (1 + (now - e->next_tick) / period) * period;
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
        if (e->next_tick) refresh_tick(e, monotonic_ns());
        if (id == 0x17 && !e->signaled) return BAD_STATE;
        e->signaled = 0;
    }
    return 0;
}

// A renderer owns a copy of the transfer even after the client closes its handle.
static uint32_t release_transfer(NxArm32 *h, Transfer *v) {
    if (v->refs > 1) { --v->refs; return 0; }
    uint32_t rc = a32_mem_unpin(&h->memory, v->addr, v->bytes);
    if (h->memory.failed) fail_locked(h, "ARM32 transfer restore failure");
    if (!rc) *v = (Transfer){0};
    return rc;
}

static uint32_t close_object(NxArm32 *h, uint32_t handle) {
    GuestEvent *e = event_for(h, handle);
    if (e) {
        if (handle == e->writer) {
            e->writer = 0;
        } else {
            e->reader = 0;
            e->renderer = NULL;
            e->next_tick = 0;
            e->vsync_addr = 0;
        }
        if (!e->writer && !e->reader) {
            e->next_tick = 0;
            e->vsync_addr = 0;
        }
        return 0;
    }
    for (unsigned i = 0; i < TRANSFERS; ++i) {
        Transfer *v = &h->transfer[i];
        if (!handle || handle != v->handle) continue;
        uint32_t rc = release_transfer(h, v);
        if (!rc) v->handle = 0;
        return rc;
    }
    return BAD_HANDLE;
}

#include "audren_ipc.inc"

static void close_session(NxArm32 *h, SmSession *session) {
    if (session->audio) audio_release(h, session);
    if (session->fs && !--session->fs->refs) fs_proxy_release(session->fs);
    *session = (SmSession){0};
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
                    refresh_tick(e, now);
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

static uint32_t cache_service(NxArm32 *h, uint32_t id, const uint32_t *r) {
    // Horizon AArch32 64From32 ABI for Flush/Store/InvalidateProcessDataCache:
    // r0 = process handle, r1 = size_lo, r2 = addr_lo, r3 = addr_hi, r4 = size_hi.
    uint32_t handle = r[0];
    uint64_t addr = r[2] | ((uint64_t)r[3] << 32);
    uint64_t size = r[1] | ((uint64_t)r[4] << 32);
    uint32_t rc = 0;
    if (handle != 0xffff8001u) rc = BAD_HANDLE;
    else if (addr + size < addr || r[3] || r[4] || addr + size > 0x100000000ull) rc = 0xd401u;
    else if (size && !guest_bytes(h, (uint32_t)addr, (uint32_t)size, 0)) rc = 0xd401u;
    else __atomic_thread_fence(__ATOMIC_SEQ_CST);
#ifdef NX_ARM32_PREPARED
    unsigned bit = 1u << (id - 0x5du);
    if (rc || !(h->cache_seen & bit)) {
        h->cache_seen |= bit;
        fprintf(stderr, "[a32] SVC 0x%02x process cache h=0x%x addr=0x%llx size=0x%llx -> 0x%x\n",
                id, handle, (unsigned long long)addr, (unsigned long long)size, rc);
    }
#else
    (void)id;
#endif
    return rc;
}

static int thread_service(uint32_t id, uint32_t *r) {
    NxArm32 *h = active->host;
    if (id == 0x0a) {
        active->exited = 1;
        longjmp(active->escape, 1);
    }
    int handled = 1;
    int yield = 0;
#ifdef NX_ARM32_PREPARED
    int gfx_guard = id == 0x01 || id == 0x02 || id == 0x04 || id == 0x05 ||
                    id == 0x08 || id == 0x15 || id == 0x16;
    int prev_gfx_mode = gfx_lock_mode;
    if (gfx_guard) {
        gfx_wrlock(h);
        gfx_lock_mode = 2;
    }
#endif
    pthread_mutex_lock(&h->lock);
    switch (id) {
    case 0x01: case 0x02: case 0x04: case 0x05: case 0x06:
        r[0] = memory_service(h, id, r);
#ifdef NX_ARM32_PREPARED
        if (r[0]) fprintf(stderr, "[a32] SVC 0x%02x failed result 0x%x\n", id, r[0]);
#endif
        break;
    case 0x08: {
        uint32_t prio = r[0], entry = r[1], handle = 0;
        r[0] = create_worker(h, r, &handle);
        r[1] = handle;
#ifdef NX_ARM32_PREPARED
        static unsigned create_logs;
        if (r[0] || create_logs++ < 8)
            fprintf(stderr, "[a32] CreateThread prio %u entry 0x%08x sp 0x%08x core %d -> 0x%x (h=0x%x)\n",
                    prio, entry, r[3], (int32_t)r[4], r[0], handle);
#else
        (void)prio; (void)entry;
#endif
        break;
    }
    case 0x09:
        r[0] = start_worker(h, r[0]);
#ifdef NX_ARM32_PREPARED
        if (r[0]) fprintf(stderr, "[a32] StartThread failed result 0x%x\n", r[0]);
#endif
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
        uint32_t addr = r[1], handle;
        r[0] = create_transfer(h, addr, r[2], r[3], &handle);
        r[1] = handle;
#ifdef NX_ARM32_PREPARED
        fprintf(stderr, "[a32] CreateTransferMemory addr 0x%x bytes %u perm %u -> 0x%x (h=0x%x)\n",
                addr, r[2], r[3], r[0], handle);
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
            close_session(h, session);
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
#ifdef NX_ARM32_PREPARED
    case 0x26: {
        uint32_t reason = r[0], ptr = r[1], sz = r[2], res = 0;
        if (ptr && sz >= 4 && guest_bytes(h, ptr, 4, 0)) res = rd(h->window + ptr);
        fprintf(stderr, "[a32] svcBreak reason 0x%x ptr 0x%x size %u result 0x%x last_nvn %s PC 0x%08x LR 0x%08x\n",
                reason, ptr, sz, res, a32_last_nvn_name(),
                r[15], r[14]);
        {
            // The caller chain, for a symbol lookup in the game's own code: words on the guest
            // stack that point into a module's text (ARM or Thumb), and the registers.
            uint32_t sp = r[13], seen = 0;
            char line[512];
            int n = snprintf(line, sizeof line, "[a32] svcBreak stack 0x%08x code words:", sp);
            for (uint32_t i = 0; i < 256 && seen < 16 && n < (int)sizeof line - 12; ++i) {
                if (!guest_bytes(h, sp + 4 * i, 4, 0)) break;
                uint32_t w = rd(h->window + sp + 4 * i), pc = w & ~1u;
                const arm32_mod_desc_t *d = h->directory[pc >> 16];
                if (d && pc - d->guest_base < d->text_size) {
                    n += snprintf(line + n, sizeof line - n, " +0x%x:%08x", 4 * i, w);
                    ++seen;
                }
            }
            fprintf(stderr, "%s\n", line);
            break_symbol(r[15]);
            break_symbol(r[14]);
            for (uint32_t i = 0, named = 0; i < 256 && named < 24; ++i) {
                if (!guest_bytes(h, sp + 4 * i, 4, 0)) break;
                uint32_t w = rd(h->window + sp + 4 * i);
                const arm32_mod_desc_t *d = h->directory[(w & ~1u) >> 16];
                if (d && (w & ~1u) - d->guest_base < d->text_size) {
                    break_symbol(w);
                    ++named;
                }
            }
            fprintf(stderr, "[a32] svcBreak regs r0-r12 %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
                    r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11], r[12]);
            // An SDK-style abort passes its condition, function and file as strings: any register
            // that points at a short printable string is shown (at most 160 bytes, up to its NUL).
            for (unsigned i = 0; i < 13; ++i) {
                uint32_t p = r[i];
                char text[161];
                unsigned len = 0;
                while (len < 160 && guest_bytes(h, p + len, 1, 0)) {
                    uint8_t ch = h->window[p + len];
                    if (!ch || ch < 0x20 || ch > 0x7e) break;
                    text[len++] = (char)ch;
                }
                if (len >= 3 && guest_bytes(h, p + len, 1, 0) && !h->window[p + len]) {
                    text[len] = 0;
                    fprintf(stderr, "[a32] svcBreak r%u string \"%s\"\n", i, text);
                }
            }
        }
        if (reason & 0x80000000u) {
            r[0] = 0;
        } else {
            handled = 0;
        }
        break;
    }
    case 0x27: {
        uint32_t ptr = r[0], len = r[1];
        if (ptr && len) {
            uint32_t n = len > 256 ? 256 : len;
            if (guest_bytes(h, ptr, n, 0))
                fprintf(stderr, "[a32] debug: %.*s\n", (int)n, (const char *)(h->window + ptr));
        }
        r[0] = 0;
        break;
    }
#endif
    case 0x29:
        handled = get_info(h, r);
        break;
    case 0x5d: case 0x5e: case 0x5f:
        r[0] = cache_service(h, id, r);
        break;
    default:
        handled = thread_query(id, r);
        break;
    }
    int interrupted = (id == 0x18 || id == 0x0b || id == 0x1a || id == 0x1c || id == 0x34) && (h->stopping || h->failure);
    int memory_failed = h->memory.failed;
    pthread_mutex_unlock(&h->lock);
#ifdef NX_ARM32_PREPARED
    if (gfx_guard) {
        gfx_lock_mode = prev_gfx_mode;
        gfx_wrunlock(h);
    }
#endif
    if (memory_failed) stop("ARM32 memory protection failure");
    // Do not jump out of a locked critical section or leave retained targets.
    if (interrupted) {
        active->exited = 1;
        longjmp(active->escape, 1);
    }
    if (yield) sched_yield();
    return handled;
}

static void svc_dispatch_body(uint32_t id, arm32_ctx_t *c);
void arm32_svc_dispatch(uint32_t id, arm32_ctx_t *c) {
#ifdef NX_ARM32_PREPARED
    if (id != 0x1e && trace_take(active, 0x10000u | id)) {   // not GetSystemTick: a register read, no wait
        uint32_t a[4] = {c->r[0], c->r[1], c->r[2], c->r[3]}, lr = c->r[14];
        svc_dispatch_body(id, c);
        trace_line("svc", NULL, id, a, lr, c);
        return;
    }
#endif
    svc_dispatch_body(id, c);
}

static void svc_dispatch_body(uint32_t id, arm32_ctx_t *c) {
    // GetSystemTick returns the counter itself in r0 (low) and r1 (high).
    // Avoid the ARM64 dispatcher's legacy Result and hook-pack conventions.
    if (id == 0x1e) {
        uint64_t ticks = a32_system_tick();
        c->r[0] = (uint32_t)ticks;
        c->r[1] = (uint32_t)(ticks >> 32);
        return;
    }
#ifdef NX_ARM32_PREPARED
    A32ThreadStats *s = &active->timing;
    uint64_t start = !active_cpu && s->start ? monotonic_ns() : 0;
#endif
    int handled = thread_service(id, c->r);
#ifdef NX_ARM32_PREPARED
    if (start) {
        uint64_t elapsed = monotonic_ns() - start;
        ++s->services;
        s->svc += elapsed;
        if (id == 0x0b || id == 0x18 || id == 0x1a || id == 0x1c || id == 0x34)
            s->sync += elapsed;
    }
#endif
    if (handled) return;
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
#ifdef NX_ARM32_PREPARED
    // Match hle_nvn.c cmd_cb_fault: an nn::gfx command-memory callback with no
    // game OOM handler set branches to 0 within its prologue; return cleanly so
    // PN lends a host segment instead of trapping.
    if (active_cb_pc && !c->r[15] && c->r[14] >= active_cb_pc + 4 &&
        c->r[14] - active_cb_pc <= 0x100) {
        c->r[15] = c->r[14];
        return;
    }
#else
    (void)c;
#endif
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
#ifdef NX_ARM32_PREPARED
    extern void vka_a32_guest_window(uint8_t *base, size_t size);
    vka_a32_guest_window(h->window, WINDOW);
#endif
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
