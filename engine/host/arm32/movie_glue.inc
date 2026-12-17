// Included by runtime.c (NX_ARM32_PREPARED): the ARM32 movie::Decoder take-over's runtime
// side (movie.c has the protocol). At load the guest's GOT / PLT entries for movie::Decoder's
// methods are pointed at slots A32_MOVIE_FIRST + method, as a32_bind_forced does for its
// table. Those slots are served here without the graphics lock: a method may run guest code
// (the SDK's Buffer / MediaData accessors, nn::os::SignalEvent, malloc) on the calling thread.
#include "movie.h"

enum { A32_MOVIE_NAMES = 48 };
_Static_assert(A32_NVN_FIRST + A32_NVN_LIMIT <= A32_MOVIE_FIRST, "movie slot overlap");
_Static_assert(A32_MOVIE_FIRST + A32_MOVIE_METHODS <= ARM32_HLE_MAX_SLOTS, "movie slot limit");

static struct { char name[160]; int method; } movie_names[A32_MOVIE_NAMES];
static unsigned movie_name_count;

static void movie_visit(void *ctx, const char *name, uint32_t guest, uint32_t size) {
    (void)ctx; (void)size;
    if (strncmp(name, "_ZN5movie7Decoder", 17) && strncmp(name, "_ZNK5movie7Decoder", 18)) return;
    int m = a32_movie_method(name);
    if (m < 0) {
        fprintf(stderr, "[a32] movie: %s is not served on the host\n", name);
        return;
    }
    if (movie_name_count < A32_MOVIE_NAMES && strlen(name) < sizeof movie_names[0].name) {
        strcpy(movie_names[movie_name_count].name, name);
        movie_names[movie_name_count++].method = m;
    }
    a32_movie_note(guest, m);
}

static uint32_t movie_lookup(void *ctx, const char *name, int function) {
    const A32Set *set = ctx;
    uint32_t a = 0;
    for (size_t i = 0; i < set->count; ++i)
        if (function ? a32_entry(set, i, name, &a) : a32_symbol(set, i, name, &a)) return a;
    return 0;
}

// Point every GOT / PLT entry of a served method at its slot. Off with DM_A32_MOVIE=0.
static void movie_bind(A32Set *set) {
    const char *e = getenv("DM_A32_MOVIE");
    movie_name_count = 0;
    if (e && e[0] == '0') return;
    for (size_t i = 0; i < set->count; ++i) a32_each_function(set, i, movie_visit, NULL);
    if (!movie_name_count || !a32_movie_resolve(movie_lookup, set)) return;
    unsigned patched[MAX_MODULES] = {0}, total = 0;
    for (size_t i = 0; i < set->count && i < MAX_MODULES; ++i) {
        Module *m = &set->modules[i];
        for (unsigned plt = 0; plt < 2; ++plt) {
            uint32_t bytes = m->tag[plt ? PLTRELSZ : RELSZ], base = m->tag[plt ? JMPREL : REL];
            for (uint32_t off = 0; off + 8 <= bytes; off += 8) {
                const uint8_t *r = m->data + base + off;
                uint32_t info = rd(r + 4), kind = info & 255;
                if (kind != 21 && kind != 22) continue;
                const uint8_t *sym = m->data + m->tag[SYMTAB] + 16 * (info >> 8);
                if (!(sym[12] >> 4) || (sym[13] & 3)) continue;
                const char *name = (const char *)m->data + m->tag[STRTAB] + rd(sym);
                for (unsigned j = 0; j < movie_name_count; ++j) {
                    if (strcmp(name, movie_names[j].name)) continue;
                    uint32_t address = ARM32_HLE_BASE + 4 * (A32_MOVIE_FIRST + (uint32_t)movie_names[j].method);
                    memcpy(m->data + rd(r), &address, sizeof address);
                    ++patched[i];
                    ++total;
                    break;
                }
            }
        }
    }
    fprintf(stderr, "[a32] movie: host decoder bound, %u methods, %u GOT/PLT entries:", movie_name_count, total);
    for (size_t i = 0; i < set->count && i < MAX_MODULES; ++i)
        if (patched[i]) fprintf(stderr, " m%zu %u", i, patched[i]);
    fputc('\n', stderr);
}

static _Thread_local uint32_t movie_sp, movie_floor;

static uint32_t movie_stack_floor(const NxArm32 *h, uint32_t sp) {
    for (unsigned i = 0; i <= WORKERS; ++i) {
        if (i && h->workers[i - 1].state == EMPTY) continue;
        const GuestThread *t = i ? &h->workers[i - 1].thread : &h->main_thread;
        uint32_t lo = t->mapped_stack ? t->mapped_stack->dst : t->stack_top - t->stack_bytes;
        uint32_t sz = t->mapped_stack ? t->mapped_stack->size : t->stack_bytes;
        if (sz && sp > lo && sp <= lo + sz) return lo;
    }
    return sp > 0x4000 ? sp - 0x4000 : 0; // a stack the runtime did not allocate: 16 KB assumed
}

static void *movie_map(void *ctx, uint32_t addr, uint32_t len, int write) {
    (void)ctx;
    return len ? map_graphics(addr, len, write) : NULL;
}

static void movie_prepare(void *ctx, void *host, size_t len) {
    (void)ctx;
    a32_guest_write_prepare(host, len);
}

static uint32_t movie_push(void *ctx, const void *data, uint32_t len) {
    (void)ctx;
    uint32_t n = (len + 7) & ~7u;
    if (!movie_sp || movie_sp - movie_floor < n + 1024) return 0;
    uint32_t at = movie_sp - n;
    void *p = map_graphics(at, len, 1);
    if (!p) return 0;
    memcpy(p, data, len);
    movie_sp = at;
    return at;
}

// Guest code on the calling thread, as run_guest_callback but returning r0 and taking no lock.
static int movie_guest_call(void *ctx, uint32_t pc, const uint32_t *a, unsigned n, uint32_t *ret) {
    (void)ctx;
    GuestThread *t = active;
    if (!t || !t->host || n > 8) return 0;
    NxArm32 *h = t->host;
    if (!valid_entry(h, pc)) return 0;
    uint32_t sp = (movie_sp - 32) & ~7u;
    if (sp < movie_floor + 768) return 0;
    if (n > 4) {
        void *p = map_graphics(sp, 4 * (n - 4), 1);
        if (!p) return 0;
        memcpy(p, a + 4, 4 * (n - 4));
    }
    arm32_ctx_t *outer = active_cpu;
    arm32_ctx_t nested = {
        .guest_base = h->window, .mod_dir = h->directory, .tls32 = t->tls,
        .tpidrurw = outer ? outer->tpidrurw : t->cpu.tpidrurw,
        .svc_tramp = (void *)arm32_svc_trampoline,
        .hle_tramp = (void *)arm32_hle_trampoline,
        .cntpct_tramp = (void *)arm32_cntpct_trampoline,
        .fallback_tramp = (void *)arm32_fallback_trampoline,
    };
    for (unsigned i = 0; i < n && i < 4; ++i) nested.r[i] = a[i];
    nested.r[13] = sp;
    nested.r[14] = ARM32_RETURN_SENTINEL;
    uint32_t saved_sp = movie_sp, saved_floor = movie_floor, prev_cb = active_cb_pc;
    active_cb_pc = 0;
    arm32_enter(&nested, pc);
    active_cb_pc = prev_cb;
    active_cpu = outer;
    movie_sp = saved_sp;
    movie_floor = saved_floor;
    *ret = nested.r[0];
    return 1;
}

static uint32_t movie_method_address(void *ctx, unsigned method) {
    (void)ctx;
    return method < A32_MOVIE_METHODS ? ARM32_HLE_BASE + 4 * (A32_MOVIE_FIRST + method) : 0;
}

static void movie_dispatch(NxArm32 *h, unsigned method, arm32_ctx_t *c) {
    arm32_ctx_t *prev = active_cpu;
    uint32_t prev_sp = movie_sp, prev_floor = movie_floor;
    active_cpu = c;
    movie_floor = movie_stack_floor(h, c->r[13]);
    movie_sp = (c->r[13] - 64) & ~7u;
    const A32MovieGuest g = {h, movie_map, movie_prepare, movie_push, movie_guest_call, movie_method_address};
    a32_movie_call(&g, method, c->r, c->r[13]);
    movie_sp = prev_sp;
    movie_floor = prev_floor;
    active_cpu = prev;
}
