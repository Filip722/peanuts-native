// Device test of the a32 runtime core (run on an arm64 Android device through adb; dm/host/a32/test/build.sh):
// the fixture program's translation (dm/tools/tests/a32_fixture_blob.py), loaded by hand at a non-zero low address.
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "../a32_rt.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// a32_host.h, as the test host
static int svc_seen;
int a32_host_svc(a32_ctx *c, uint32_t num) { if (num != 0x27) return 0; svc_seen++; c->r[0] = c->r[0] * 2; return 1; }
int a32_host_undef(a32_ctx *c, uint32_t word) { (void)c; (void)word; return 0; }
int a32_host_bridge(a32_ctx *c, uint32_t slot) { (void)c; (void)slot; return 0; }   // no host functions here: a bridge call stops the run
#define FAR 0x7000000u   // an address in no module that the host serves (as it serves a host function's stand-in)
int a32_host_miss(a32_ctx *c, uint32_t pc) { if (pc != FAR) return 0; c->r[0] = 77; c->next_pc = c->r[14]; return 1; }
void a32_host_log(const char *fmt, ...) { va_list a; va_start(a, fmt); vprintf(fmt, a); va_end(a); printf("\n"); }

// calls fn(arg) with x19-x28 and d8-d15 set to known values; returns a bit mask of those that came back changed
uint64_t cs_probe(int (*fn)(void *), void *arg);
__asm__(".text\n.global cs_probe\ncs_probe:\n"
    "stp x29, x30, [sp, #-176]!\n stp x19, x20, [sp, #16]\n stp x21, x22, [sp, #32]\n stp x23, x24, [sp, #48]\n stp x25, x26, [sp, #64]\n"
    "stp x27, x28, [sp, #80]\n stp d8, d9, [sp, #96]\n stp d10, d11, [sp, #112]\n stp d12, d13, [sp, #128]\n stp d14, d15, [sp, #144]\n"
    "mov x9, x0\n mov x0, x1\n"
    "mov x19, #0x1901\n mov x20, #0x2002\n mov x21, #0x2103\n mov x22, #0x2204\n mov x23, #0x2305\n mov x24, #0x2406\n mov x25, #0x2507\n"
    "mov x26, #0x2608\n mov x27, #0x2709\n mov x28, #0x280a\n fmov d8, x19\n fmov d9, x20\n fmov d10, x21\n fmov d11, x22\n"
    "fmov d12, x23\n fmov d13, x24\n fmov d14, x25\n fmov d15, x26\n"
    "blr x9\n mov x0, #0\n"
    "mov x9, #0x1901\n cmp x19, x9\n cset x10, ne\n orr x0, x0, x10, lsl #0\n"
    "mov x9, #0x2002\n cmp x20, x9\n cset x10, ne\n orr x0, x0, x10, lsl #1\n"
    "mov x9, #0x2103\n cmp x21, x9\n cset x10, ne\n orr x0, x0, x10, lsl #2\n"
    "mov x9, #0x2204\n cmp x22, x9\n cset x10, ne\n orr x0, x0, x10, lsl #3\n"
    "mov x9, #0x2305\n cmp x23, x9\n cset x10, ne\n orr x0, x0, x10, lsl #4\n"
    "mov x9, #0x2406\n cmp x24, x9\n cset x10, ne\n orr x0, x0, x10, lsl #5\n"
    "mov x9, #0x2507\n cmp x25, x9\n cset x10, ne\n orr x0, x0, x10, lsl #6\n"
    "mov x9, #0x2608\n cmp x26, x9\n cset x10, ne\n orr x0, x0, x10, lsl #7\n"
    "mov x9, #0x2709\n cmp x27, x9\n cset x10, ne\n orr x0, x0, x10, lsl #8\n"
    "mov x9, #0x280a\n cmp x28, x9\n cset x10, ne\n orr x0, x0, x10, lsl #9\n"
    "fmov x9, d8\n mov x11, #0x1901\n cmp x9, x11\n cset x10, ne\n orr x0, x0, x10, lsl #10\n"
    "fmov x9, d15\n mov x11, #0x2608\n cmp x9, x11\n cset x10, ne\n orr x0, x0, x10, lsl #11\n"
    "ldp x19, x20, [sp, #16]\n ldp x21, x22, [sp, #32]\n ldp x23, x24, [sp, #48]\n ldp x25, x26, [sp, #64]\n ldp x27, x28, [sp, #80]\n"
    "ldp d8, d9, [sp, #96]\n ldp d10, d11, [sp, #112]\n ldp d12, d13, [sp, #128]\n ldp d14, d15, [sp, #144]\n"
    "ldp x29, x30, [sp], #176\n ret\n");

#define GBASE 0x30000000u
#define STACK 0x30800000u
#define BRIDGE 0x30F00000u

static a32_rt rt; static a32_module mod;
static uint32_t off_main, off_call_via, off_call_svc, magic_lr;

static int run_main(void *arg) {
    a32_ctx *c = arg;
    uint32_t n = c->r[0];
    int stop;
    uint32_t a[1] = {n};
    c->r[0] = a32_call(&rt, c, GBASE + off_main, 1, a, &stop);
    return stop;
}

int main(int argc, char **argv) {
    FILE *f = fopen(argc > 1 ? argv[1] : "fixture.bin", "rb");
    if (!f) { perror("fixture.bin"); return 2; }
    static uint8_t buf[1 << 22];
    size_t got = fread(buf, 1, sizeof buf, f); fclose(f);
    uint32_t *h = (uint32_t *)buf;
    if (memcmp(buf, "A32F", 4)) { printf("bad blob\n"); return 2; }
    uint32_t n_expect = h[1], img_n = h[2], code_n = h[3], table_n = h[4], nrel = h[5];
    off_main = h[6]; off_call_via = h[7]; off_call_svc = h[8]; magic_lr = h[9];
    uint32_t *expect = h + 10;
    uint8_t *img = (uint8_t *)(expect + n_expect), *codef = img + img_n, *tablef = codef + code_n;
    uint32_t *relative = (uint32_t *)(tablef + table_n);
    if ((uint8_t *)(relative + nrel) - buf != (long)got) { printf("bad blob size\n"); return 2; }

    uint8_t *g = mmap((void *)(uintptr_t)GBASE, 0x1000000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (g != (void *)(uintptr_t)GBASE) { printf("low map failed\n"); return 3; }
    memcpy(g, img, img_n);
    for (uint32_t i = 0; i < nrel; i++) *(uint32_t *)(g + relative[i]) += GBASE;

    a32_code_file cf;
    if (a32_code_parse(codef, code_n, tablef, table_n, &cf)) { printf("bad code/table file\n"); return 4; }
    if (a32_module_map(&mod, &cf, GBASE, "fixture")) { printf("map failed\n"); return 4; }
    rt.mods = &mod; rt.n_mods = 1; rt.bridge_lo = BRIDGE; rt.bridge_hi = BRIDGE + 0x1000; rt.stop_pc = magic_lr;

    {   // a host address in translated code names the guest instruction it translates (the crash report's)
        uint32_t k = (off_main - mod.code_lo) / 4, k2 = k + 1;
        while (k2 < mod.table_n && !mod.table[k2]) k2++;
        const uint8_t *h = mod.code + mod.table[k];
        a32_module *mm = NULL;
        CHECK(a32_guest_pc_of(&rt, h, &mm) == GBASE + off_main && mm == &mod, "guest pc of main's translation %#x", a32_guest_pc_of(&rt, h, &mm));
        CHECK(mod.table[k2] - mod.table[k] < 8 || a32_guest_pc_of(&rt, h + 4, NULL) == GBASE + off_main, "inside main's first translation %#x",
              a32_guest_pc_of(&rt, h + 4, NULL));
        CHECK(a32_guest_pc_of(&rt, &fails, NULL) == 0, "a host address outside the code");
    }
    static a32_ctx c;
    for (uint32_t n = 0; n < n_expect; n++) {   // the fixture: fib, jump tables, setjmp/longjmp, a data function pointer
        memset(&c, 0, sizeof c); c.r[13] = STACK + 0x10000; c.r[0] = n;
        uint64_t changed = cs_probe(run_main, &c);
        CHECK(c.r[0] == expect[n], "main(%u) = %u, want %u", n, c.r[0], expect[n]);
        CHECK(changed == 0, "main(%u): callee-saved registers changed, mask %#llx", n, (unsigned long long)changed);
    }

    for (uint32_t n = 0; n < n_expect; n++) {   // one entry runs main to its return: calls through registers, jump tables and returns stay in translated code
        memset(&c, 0, sizeof c); c.r[13] = STACK + 0x10000; c.r[0] = n; c.r[14] = magic_lr;
        a32_enter(&c, mod.code + mod.table[(off_main - mod.code_lo) / 4]);
        CHECK(c.exit_reason == A32_EXIT_LOOKUP && c.next_pc == magic_lr && c.r[0] == expect[n], "main(%u) in one entry: reason %u at %#x, r0 %u want %u", n, c.exit_reason, c.next_pc, c.r[0], expect[n]);
    }

    // a call through a register into the bridge range stops there with lr = the return address; resuming at lr finishes it
    memset(&c, 0, sizeof c); c.r[13] = STACK + 0x10000;
    int stop; uint32_t a[2] = {5, BRIDGE + 0x40};
    a32_call(&rt, &c, GBASE + off_call_via, 2, a, &stop);
    CHECK(stop == A32_STOP_BRIDGE, "call_via stop %d, want BRIDGE", stop);
    CHECK(c.next_pc == BRIDGE + 0x40, "bridge next_pc %#x", c.next_pc);
    CHECK(c.r[14] == GBASE + off_call_via + 8, "bridge lr %#x, want %#x", c.r[14], GBASE + off_call_via + 8);
    c.r[0] = 41;   // the bridge's result
    stop = a32_run(&rt, &c, c.r[14]);
    CHECK(stop == A32_STOP_RETURN && c.r[0] == 42, "after the bridge: stop %d r0 %u, want RETURN 42", stop, c.r[0]);

    // svc: the host handler runs and the guest resumes after it
    memset(&c, 0, sizeof c); c.r[13] = STACK + 0x10000;
    uint32_t b[1] = {21};
    uint32_t r = a32_call(&rt, &c, GBASE + off_call_svc, 1, b, &stop);
    CHECK(stop == A32_STOP_RETURN && r == 42 && svc_seen == 1, "svc: stop %d r0 %u seen %d", stop, r, svc_seen);

    // an address with no translation stops MISS, an odd one THUMB
    memset(&c, 0, sizeof c);
    CHECK(a32_run(&rt, &c, GBASE + 0x800000) == A32_STOP_MISS, "miss");
    {   // an address the host serves: a call there returns what the host gave
        int st; uint32_t a[1] = {0};
        uint32_t r = a32_call(&rt, &c, FAR, 1, a, &st);
        CHECK(st == A32_STOP_RETURN && r == 77, "a host-served address: stop %d r0 %u", st, r);
    }
    CHECK(a32_run(&rt, &c, GBASE + off_main + 1) == A32_STOP_THUMB, "thumb");

    printf(fails ? "FAIL (%d)\n" : "PASS\n", fails);
    return fails != 0;
}
