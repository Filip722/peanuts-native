/* The app's host running a 32-bit game (pack.tsv: arch a32) through the a32 runtime: modules loaded below 4 GB, the
   OS layer's svcs and the rest through the host's own svc_dispatch, host-replaced SDK functions (the HLE_FORCE table,
   matched by their 32-bit names) bound to bridge addresses. The bridges themselves are the next step: a call to one
   ends the run with its name logged. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../dm.h"
#include "../hle.h"
#include "../plat/plat.h"
#include "a32_load.h"
#include "a32_start.h"

static a32_rt g_rt; static a32_os g_os; static a32_ctx g_main;

void a32_host_log(const char *fmt, ...) {
    char b[1024]; va_list a; va_start(a, fmt); vsnprintf(b, sizeof b, fmt, a); va_end(a);
    LOG("%s", b);
}
int a32_host_svc(a32_ctx *c, uint32_t num) { return a32_os_svc(&g_os, c, num); }
int a32_host_undef(a32_ctx *c, uint32_t word) { return a32_os_undef(&g_os, c, word); }
int a32_host_svc64(uint32_t num, uint64_t *x) {
    uint64_t svc_dispatch(int, uint64_t *, uint64_t); void thr_svc_enter(uint64_t *, uint64_t), thr_svc_leave(void);
    uint64_t regs[32] = {0};
    memcpy(regs, x, 8 * sizeof *x);
    thr_svc_enter(regs, 0); svc_dispatch((int)num, regs, 0); thr_svc_leave();
    memcpy(x, regs, 8 * sizeof *x);
    return 1;
}

/* the force table by name (a hash over plat_table("swforce")) */
static const hle_force_ent *g_force; static unsigned g_nforce, *g_fidx, g_fmask;
static unsigned fnv(const char *s) { unsigned h = 2166136261u; while (*s) h = (h ^ (unsigned char)*s++) * 16777619u; return h; }
static void force_index(void) {
    unsigned long sz; g_force = (const hle_force_ent *)plat_table("swforce", &sz);
    g_nforce = g_force ? (unsigned)(sz / sizeof *g_force) : 0;
    unsigned cap = 16; while (cap < 2 * g_nforce + 16) cap <<= 1;
    g_fidx = calloc(cap, sizeof *g_fidx); g_fmask = cap - 1;
    for (unsigned i = 0; i < g_nforce; i++) {
        unsigned j = fnv(g_force[i].name) & g_fmask;
        while (g_fidx[j]) j = (j + 1) & g_fmask;
        g_fidx[j] = i + 1;
    }
}
static const char *force_name(const char *n) {
    for (unsigned j = fnv(n) & g_fmask; g_fidx[j]; j = (j + 1) & g_fmask)
        if (!strcmp(g_force[g_fidx[j] - 1].name, n)) return g_force[g_fidx[j] - 1].name;
    return NULL;
}
/* the 64-bit name a 32-bit mangled name is spelled as: size_t / uint64_t (j / y) are m there, ptrdiff_t / int64_t (i / x)
   l; identifiers (<length><name>) untouched (dm/tools/a32/bridge_names.py does the same the other way). The force table's
   entry when exactly one spelling is in it */
const char *a32_force_name64(const char *n32) {
    if (!g_force) force_index();
    const char *hit = force_name(n32);
    if (hit) return hit;
    size_t len = strlen(n32);
    int pos[12], np = 0;
    for (size_t i = 2; i < len && np < 12;) {
        if (n32[i] >= '0' && n32[i] <= '9') { size_t k = 0; while (i < len && n32[i] >= '0' && n32[i] <= '9') k = 10 * k + (size_t)(n32[i++] - '0'); i += k; continue; }
        if (strchr("jyix", n32[i])) pos[np++] = (int)i;
        i++;
    }
    if (!np) return NULL;
    char buf[1024];
    if (len >= sizeof buf) return NULL;
    const char *found = NULL;
    for (unsigned mask = 1; mask < 1u << np; mask++) {   /* each subset of the positions widened */
        memcpy(buf, n32, len + 1);
        for (int b = 0; b < np; b++) if (mask >> b & 1) buf[pos[b]] = strchr("jy", n32[pos[b]]) ? 'm' : 'l';
        const char *f = force_name(buf);
        if (f) { if (found && found != f) return NULL; found = f; }
    }
    return found;
}

static char **g_slot32; static const char **g_slot64; static int g_slots, g_slot_cap;
static uint32_t bind(void *user, const char *name, int flags) {
    (void)user;
    const char *n64 = a32_force_name64(name);
    if (!n64 && (flags & (A32_BIND_DEFINED | A32_BIND_WEAK))) return 0;
    if (g_slots == g_slot_cap) {
        g_slot_cap = g_slot_cap ? 2 * g_slot_cap : 1024;
        g_slot32 = realloc(g_slot32, sizeof *g_slot32 * (size_t)g_slot_cap); g_slot64 = realloc(g_slot64, sizeof *g_slot64 * (size_t)g_slot_cap);
        if (!g_slot32 || !g_slot64) die("a32: out of memory");
    }
    if (4u * (uint32_t)g_slots >= g_rt.bridge_hi - g_rt.bridge_lo) die("a32: more bridge slots than the bridge page holds");
    g_slot32[g_slots] = strdup(name); g_slot64[g_slots] = n64 ? n64 : "(defined by no module)";
    return g_rt.bridge_lo + 4 * (uint32_t)g_slots++;
}

int a32_pack_is(const char *dir) {
    char path[1024], line[256]; int yes = 0;
    if (snprintf(path, sizeof path, "%s/pack.tsv", dir) >= (int)sizeof path) return 0;
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    while (fgets(line, sizeof line, f)) if (!strncmp(line, "arch\ta32", 8)) yes = 1;
    fclose(f);
    return yes;
}

void a32_app_preload(const char *dir, const char **names, int n) {
    g_rt.bridge_lo = a32_mem_reserve(0x10000, 0x10000);
    if (!g_rt.bridge_lo) die("a32: no room below 4 GB for the bridge page");
    g_rt.bridge_hi = g_rt.bridge_lo + 0xFFF0; g_rt.stop_pc = g_rt.bridge_lo + 0xFFF0;
    a32_gap gap[4]; int ng = a32_mem_gaps(gap, 4);
    LOG("a32: a 32-bit game; largest free range below 4 GB %#x-%#x (%u MB)", ng ? gap[0].lo : 0, ng ? gap[0].hi : 0, ng ? (gap[0].hi - gap[0].lo) >> 20 : 0);
    int unresolved = a32_load(&g_rt, dir, names, n, bind, NULL);
    if (unresolved < 0) die("a32: the modules could not be loaded (above)");
    LOG("a32: %d modules loaded, %d host-replaced or missing names on the bridge page, %d unresolved", g_rt.n_mods, g_slots, unresolved);
    static const uint32_t heaps[] = {0x50000000u, 0x38000000u, 0x28000000u, 0x18000000u};
    for (size_t i = 0; i < sizeof heaps / sizeof *heaps; i++)
        if (!a32_os_init(&g_os, &g_rt, heaps[i], 0x8000000u, 0x4000000u)) return;
    die("a32: no room below 4 GB for the heap");
}

void a32_app_guest_main(int argc, char **argv) {
    void guest_thread_init(void); uint32_t svc_thread_main_init(void);
    guest_thread_init();
    uint32_t hmain = svc_thread_main_init();
    if (a32_main_thread(&g_os, &g_main, 0x100000, argc, (const char *const *)argv)) die("a32: no main thread");
    const char *step = "";
    int stop = a32_start(&g_os, &g_main, hmain, &step);
    a32_module *m = a32_module_of(&g_rt, g_main.r[14]);
    if (stop == A32_STOP_BRIDGE) {
        int i = (int)((g_main.next_pc - g_rt.bridge_lo) / 4);
        LOG("a32: first host call %s [%s] during %s, from %s+%#x", g_slot32[i], g_slot64[i], step, m ? m->name : "?", m ? g_main.r[14] - m->base : g_main.r[14]);
        die("a32: the 32-bit SDK bridges are not written yet: a 32-bit game stops at its first host call");
    }
    a32_module *pm = a32_module_of(&g_rt, g_main.next_pc);
    LOG("a32: stopped %s during %s at %#x (%s+%#x), lr %#x, exit arg %#x", a32_stop_name(stop), step, g_main.next_pc, pm ? pm->name : "?",
        pm ? g_main.next_pc - pm->base : 0, g_main.r[14], g_main.exit_arg);
    die("a32: the game stopped");
}
