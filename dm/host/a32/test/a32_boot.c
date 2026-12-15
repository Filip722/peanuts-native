// Standalone boot of a 32-bit game's translated modules on a device (no app): loads <dir>/<module>.a32image/.a32code/
// .a32table, binds the host-replaced SDK names (a32/bridge_names.py output) to bridge addresses, runs the SDK startup
// the 64-bit host runs (dm/host/main.c guest_main) and stops at the first call into a host-replaced function:
//   a32_boot <dir> <bridge_names.tsv> main subsdk0 sdk
// Svcs the host would serve are answered minimally here, each logged; the first one it cannot answer stops the run.
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/random.h>
#include "../a32_load.h"
#include "../a32_os.h"
#include "../a32_start.h"

static a32_rt rt; static a32_os os; static a32_ctx ctx;
static char **slot_name; static char **slot_name64; static int slots, slot_cap;
static char **force32, **force64; static int nforce;

void a32_host_log(const char *fmt, ...) { va_list a; va_start(a, fmt); vprintf(fmt, a); va_end(a); printf("\n"); }
static int trace;
int a32_host_svc(a32_ctx *c, uint32_t num) {
    if (trace) printf("a32: svc %#x r0-r3 %#x %#x %#x %#x\n", num, c->r[0], c->r[1], c->r[2], c->r[3]);
    return a32_os_svc(&os, c, num);
}
int a32_host_undef(a32_ctx *c, uint32_t word) { return a32_os_undef(&os, c, word); }
int a32_host_miss(a32_ctx *c, uint32_t pc) { (void)c; (void)pc; return 0; }
int a32_host_bridge(a32_ctx *c, uint32_t slot) { (void)c; (void)slot; return 0; }   // no host functions here: a bridge call stops the run

static uint64_t ticks(void) { uint64_t v; __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(v)); return v; }

int a32_host_svc64(uint32_t num, uint64_t *x) {
    switch (num) {
    case 0x27: printf("a32: OutputDebugString: %.*s\n", (int)x[1], (const char *)(uintptr_t)x[0]); x[0] = 0; return 1;
    case 0x29: {   // GetInfo ids the app's host answers; the minimum a boot needs here
        uint64_t v;
        switch (x[1]) {
        case 0: v = 0xF; break;                          // CoreMask
        case 1: v = 0xFFFFFFFFFFFFFFFFull; break;        // PriorityMask
        case 8: v = 0; break;                            // IsCurrentProcessBeingDebugged
        case 11: if (getrandom(&v, sizeof v, 0) != sizeof v) v = ticks(); break;   // RandomEntropy
        case 16: case 17: v = 0; break;                  // SystemResourceSize total / used
        case 18: v = 0x0100F4C009322000ull; break;       // ProgramId
        case 20: v = 0; break;                           // UserExceptionContextAddress
        case 21: v = os.heap_max; break;                 // TotalNonSystemMemorySize
        case 22: v = os.heap_size; break;                // UsedNonSystemMemorySize
        case 23: v = 1; break;                           // IsApplication
        case 25: v = ticks(); break;                     // ThreadTickCount
        default: printf("a32: GetInfo id %llu sub %#llx not answered\n", (unsigned long long)x[1], (unsigned long long)x[3]); return 0;
        }
        x[0] = 0; x[1] = v; return 1;
    }
    case 0x0C: x[0] = 0; x[1] = 44; return 1;            // GetThreadPriority
    case 0x10: x[0] = 0; return 1;                       // GetCurrentProcessorNumber: core 0
    case 0x25: x[0] = 0; x[1] = 1; return 1;             // GetThreadId
    case 0x0E: x[0] = 0; x[1] = 0; x[2] = 1; return 1;   // GetThreadCoreMask
    case 0x26: printf("a32: Break(%#llx, %#llx, %#llx)\n", (unsigned long long)x[0], (unsigned long long)x[1], (unsigned long long)x[2]); return 0;
    }
    printf("a32: svc %#x (%#llx %#llx %#llx %#llx) not served by this test host\n", num, (unsigned long long)x[0], (unsigned long long)x[1],
           (unsigned long long)x[2], (unsigned long long)x[3]);
    return 0;
}

static int find_force(const char *n) { for (int i = 0; i < nforce; i++) if (!strcmp(force32[i], n)) return i; return -1; }

static uint32_t bind(void *user, const char *name, int flags) {
    (void)user;
    int f = find_force(name);
    if (f < 0 && (flags & (A32_BIND_DEFINED | A32_BIND_WEAK))) return 0;   // the module's definition, or a weak 0
    for (int i = 0; i < slots; i++) if (!strcmp(slot_name[i], name)) return rt.bridge_lo + 4 * (uint32_t)i;
    if (slots == slot_cap) { slot_cap = slot_cap ? 2 * slot_cap : 1024; slot_name = realloc(slot_name, sizeof *slot_name * slot_cap); slot_name64 = realloc(slot_name64, sizeof *slot_name64 * slot_cap); }
    slot_name[slots] = strdup(name); slot_name64[slots] = f >= 0 ? force64[f] : "(not defined by any module)";
    return rt.bridge_lo + 4 * (uint32_t)slots++;
}

static void where(const char *what, uint32_t a) {
    a32_module *m = a32_module_of(&rt, a);
    if (m) printf("  %s %#x = %s+%#x\n", what, a, m->name, a - m->base);
    else printf("  %s %#x\n", what, a);
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    trace = getenv("A32_TRACE_SVC") != NULL;
    if (argc < 4) { fprintf(stderr, "usage: a32_boot <dir> <bridge_names.tsv> <module>...\n"); return 2; }
    FILE *f = fopen(argv[2], "r");
    if (!f) { perror(argv[2]); return 2; }
    char line[4096];
    while (fgets(line, sizeof line, f)) {
        char *tab = strchr(line, '\t'), *nl = strchr(line, '\n');
        if (!tab || line[0] == '#') continue;
        *tab = 0; if (nl) *nl = 0;
        force32 = realloc(force32, sizeof *force32 * (nforce + 1)); force64 = realloc(force64, sizeof *force64 * (nforce + 1));
        force32[nforce] = strdup(line); force64[nforce++] = strdup(tab + 1);
    }
    fclose(f);
    rt.bridge_lo = a32_mem_reserve(0x10000, 0x10000); rt.bridge_hi = rt.bridge_lo + 0xFFF0; rt.stop_pc = rt.bridge_lo + 0xFFF0;
    int unresolved = a32_load(&rt, argv[1], (const char *const *)argv + 3, argc - 3, bind, NULL);
    printf("a32: loaded %d modules, %d host-replaced names bound, %d bridge slots, %d unresolved\n", rt.n_mods, nforce, slots, unresolved);
    if (unresolved < 0) return 2;
    if (a32_os_init(&os, &rt, 0x60000000u, 0x10000000u, 0x10000000u)) { printf("a32: no room for the regions\n"); return 2; }

    const char *args[] = {"game"};
    if (a32_main_thread(&os, &ctx, 0x100000, 1, args)) { printf("a32: no main thread\n"); return 2; }
    const char *step = "";
    int stop = a32_start(&os, &ctx, 0x1001, &step);
    if (stop == A32_STOP_RETURN) { printf("a32: nnMain returned\n"); return 0; }
    if (stop == A32_STOP_BRIDGE) {
        int i = (int)((ctx.next_pc - rt.bridge_lo) / 4);
        printf("a32: first host call %s [%s] during %s\n", slot_name[i], slot_name64[i], step);
        where("from (lr)", ctx.r[14]);
        printf("  r0-r3 %#x %#x %#x %#x\n", ctx.r[0], ctx.r[1], ctx.r[2], ctx.r[3]);
        return 0;
    }
    printf("a32: stopped %s during %s\n", a32_stop_name(stop), step);
    where("at", ctx.next_pc); where("lr", ctx.r[14]);
    if (stop == A32_STOP_UNDEF || stop == A32_STOP_SVC_UNHANDLED) printf("  exit arg %#x\n", ctx.exit_arg);
    for (int i = 0; i < 16; i += 4) printf("  r%d-r%d %#x %#x %#x %#x\n", i, i + 3, ctx.r[i], ctx.r[i + 1], ctx.r[i + 2], ctx.r[i + 3]);
    return 1;
}
