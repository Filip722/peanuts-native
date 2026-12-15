// Device test of the 32-bit bridge (a32_bridge.c): the guest's parameters read from its 32-bit names, and calls of 64-bit host functions with the guest's
// registers and stack placed as AAPCS64 wants them (dm/host/a32/test/build.sh).
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include "../a32_bridge.h"
#include "../a32_mem.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
void a32_host_log(const char *fmt, ...) { va_list a; va_start(a, fmt); vprintf(fmt, a); va_end(a); printf("\n"); }

static void params(const char *name, int want_n, const char *want) {
    char k[32] = "";
    int n = a32_guest_params(name, k, sizeof k);
    CHECK(n == want_n && (n < 0 || !strcmp(k, want)), "%s: %d \"%s\", want %d \"%s\"", name, n, k, want_n, want);
}

static uint64_t got[8]; static double gotd[3];
static uint32_t h1(uint64_t *out, uint32_t h, int64_t off, void *buf, uint64_t n) {
    got[0] = (uint64_t)(uintptr_t)out; got[1] = h; got[2] = (uint64_t)off; got[3] = (uint64_t)(uintptr_t)buf; got[4] = n; got[5] = *out;
    *out = 0x100000005ull; return 7;
}
static void h2(void *self, uint32_t v) { got[0] = (uint64_t)(uintptr_t)self; got[1] = v; }
static uint64_t h3(uint32_t a, uint64_t b) { return b + a; }
static double h4(float a, double b, float c) { gotd[0] = a; gotd[1] = b; gotd[2] = c; return a + b + c; }
static uint32_t h5(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e, void *f) {
    got[0] = (uint64_t)(uintptr_t)f; return a + b + c + d + e;
}
static void *g_put;
static void h6(void **pp) { *pp = g_put; }
static void *h7(void) { return g_put; }
static int64_t h8(int32_t a, int64_t b) { return (int64_t)a + b; }
static void h9(void *p) { got[0] = (uint64_t)(uintptr_t)p; }
static void h10(void **pp) { got[1] = (uint64_t)(uintptr_t)*pp; }
static uint64_t hb(void) { return 0xFFFFFF01u; }   /* a bool whose upper bits AAPCS64 leaves undefined */
static void hA(void *self, int n, void *const *p) { got[0] = (uint64_t)(uintptr_t)self; got[1] = (uint64_t)n; got[2] = 0; if (p) for (int i = 0; i < n && i < 4; i++) got[2 + i] = (uint64_t)(uintptr_t)p[i]; }
static void hF(void (*cb)(void), void *p) { got[0] = (uint64_t)(uintptr_t)cb; got[1] = (uint64_t)(uintptr_t)p; }
static void *fn_hook(uint32_t guest_fn) { return (void *)(uintptr_t)(0x900000000ull + guest_fn); }   /* the app gives a thunk */
static uint64_t thunk_seen[9];
uint64_t a32_thunk_call(uint64_t i, const uint64_t *x) {   /* the thunks' C side: here a record of what arrived */
    thunk_seen[0] = i; memcpy(thunk_seen + 1, x, 8 * sizeof *x); return 0xABCD0000u + i;
}

static float sf(const a32_ctx *c, int i) { uint32_t b = (uint32_t)(c->d[i / 2] >> (32 * (i & 1))); float f; memcpy(&f, &b, 4); return f; }
static void set_sf(a32_ctx *c, int i, float f) { uint32_t b; memcpy(&b, &f, 4); int s = 32 * (i & 1); c->d[i / 2] = (c->d[i / 2] & ~(0xFFFFFFFFull << s)) | (uint64_t)b << s; }
static void set_df(a32_ctx *c, int i, double f) { memcpy(&c->d[i], &f, 8); }

int main(void) {
    // ---- the guest's parameters, read from its 32-bit names ----
    params("_ZN2nn2fs8ReadFileEPjNS0_10FileHandleExPvj", 5, "ncxpw");
    params("nndiagStartup", -2, "");
    params("_ZN2nn2oe16GetOperationModeEv", 0, "");
    params("_ZN2nn7account13ListOpenUsersEPiPNS0_3UidEi", 3, "npW");
    params("_Z1fPPvPyfd", 4, "opfd");
    params("_Z1gIiEvi", 1, "W");
    params("_ZNK2nn3hid9NpadState3GetEv", 0, "");
    params("_ZN2nn3hid22SetSupportedNpadIdTypeEPKjj", 2, "nw");
    params("_ZN2nn5audio24GetInputStreamStatisticsEPNS0_15InputStreamTypeEb", 2, "pw");
    params("_ZN2nn2fs9CloseFileENS0_10FileHandleE", 1, "c");
    params("_ZN2nn2fs12SetAllocatorEPFPvjEPFvS1_jE", 2, "pp");
    params("_Z1hPKcz", 2, "p.");
    params("_ZN2nn2os11SetHostArgvEPPc", 1, "o");
    params("_ZN2nn4time19ToCalendarTimeInUtcEPNS0_12CalendarTimeEPNS0_22CalendarAdditionalInfoERKNS0_9PosixTimeE", 3, "ppp");
    params("_ZN2nn3err14ShowErrorEndOfEPKNS_6ResultEPKcS5_", 3, "ppp");
    params("_ZN2nn2fs8MountRomEPKcPvjl", 4, "ppwW");

    // ---- calls ----
    uint32_t g = a32_mem_reserve(0x20000, 0x10000);
    CHECK(g && !a32_mem_commit(g, 0x20000, PROT_READ | PROT_WRITE), "guest memory");
    uint32_t *gw = (uint32_t *)(uintptr_t)g;
    static a32_ctx c; a32_bridge b;
    const char *why;

    // size_t * out (shadowed: the host's 8 bytes reach the guest as 4, the next word kept), int64 in r2:r3, the rest on the stack
    why = a32_bridge_plan(&b, "_Z2h1PjjxPvj", "w", "qwxpz", (void *)h1);
    CHECK(!why, "plan h1: %s", why ? why : "");
    memset(&c, 0, sizeof c);
    gw[0] = 3; gw[1] = 0xAAAAAAAA;
    c.r[0] = g; c.r[1] = 0x11; c.r[2] = 0x89ABCDEF; c.r[3] = 0x01234567; c.r[13] = g + 0x1000; c.r[14] = 0x5554;
    gw[0x1000 / 4] = g + 0x100; gw[0x1000 / 4 + 1] = 0x40;
    why = a32_bridge_call(&b, &c);
    CHECK(!why, "call h1: %s", why ? why : "");
    CHECK(got[0] != g && got[1] == 0x11 && got[2] == 0x0123456789ABCDEFull && got[3] == g + 0x100 && got[4] == 0x40 && got[5] == 3,
          "h1 args %#llx %#llx %#llx %#llx %#llx in %llu", (unsigned long long)got[0], (unsigned long long)got[1], (unsigned long long)got[2],
          (unsigned long long)got[3], (unsigned long long)got[4], (unsigned long long)got[5]);
    CHECK(gw[0] == 5 && gw[1] == 0xAAAAAAAA && c.r[0] == 7 && c.next_pc == 0x5554, "h1 out %u next %#x r0 %u pc %#x", gw[0], gw[1], c.r[0], c.next_pc);

    // a member function: the host's first parameter is this
    CHECK(!a32_bridge_plan(&b, "_ZN1A1fEj", "v", "pw", (void *)h2), "plan h2");
    memset(&c, 0, sizeof c); c.r[0] = g + 8; c.r[1] = 99; c.r[13] = g + 0x1000;
    CHECK(!a32_bridge_call(&b, &c) && got[0] == g + 8 && got[1] == 99, "h2 %#llx %llu", (unsigned long long)got[0], (unsigned long long)got[1]);

    // a 64-bit argument after one word skips r1 (r2:r3); a 64-bit result in r0:r1
    CHECK(!a32_bridge_plan(&b, "_Z2h3jy", "x", "wx", (void *)h3), "plan h3");
    memset(&c, 0, sizeof c); c.r[0] = 1; c.r[1] = 0xDEAD; c.r[2] = 0xFFFFFFFF; c.r[3] = 0x10; c.r[13] = g + 0x1000;
    CHECK(!a32_bridge_call(&b, &c) && c.r[0] == 0 && c.r[1] == 0x11, "h3 r0 %#x r1 %#x", c.r[0], c.r[1]);

    // signed: a negative int widened to int64 keeps its sign
    CHECK(!a32_bridge_plan(&b, "_Z2h8ix", "x", "wx", (void *)h8), "plan h8");
    memset(&c, 0, sizeof c); c.r[0] = (uint32_t)-5; c.r[2] = 10; c.r[13] = g + 0x1000;
    CHECK(!a32_bridge_call(&b, &c) && c.r[0] == 5 && c.r[1] == 0, "h8 r0 %#x r1 %#x", c.r[0], c.r[1]);

    // floats: s0, then the double in d1, then the next float back-fills s1; a double result in d0
    CHECK(!a32_bridge_plan(&b, "_Z2h4fdf", "d", "fdf", (void *)h4), "plan h4");
    memset(&c, 0, sizeof c); set_sf(&c, 0, 1.5f); set_df(&c, 1, 2.25); set_sf(&c, 1, 4.0f); c.r[13] = g + 0x1000;
    why = a32_bridge_call(&b, &c);
    double d0; memcpy(&d0, &c.d[0], 8);
    CHECK(!why && gotd[0] == 1.5 && gotd[1] == 2.25 && gotd[2] == 4.0 && d0 == 7.75, "h4 %g %g %g → %g", gotd[0], gotd[1], gotd[2], d0);
    (void)sf;

    // a C name: the guest's kinds follow the host's; past r3 on the guest stack
    CHECK(!a32_bridge_plan(&b, "h5", "w", "wwwwwp", (void *)h5), "plan h5");
    memset(&c, 0, sizeof c); for (int i = 0; i < 4; i++) c.r[i] = (uint32_t)(i + 1);
    c.r[13] = g + 0x2000; gw[0x2000 / 4] = 5; gw[0x2000 / 4 + 1] = g + 0x30;
    CHECK(!a32_bridge_call(&b, &c) && c.r[0] == 15 && got[0] == g + 0x30, "h5 %u %#llx", c.r[0], (unsigned long long)got[0]);

    // a pointer the host writes through a void **: 4 bytes in the guest; one above 4 GB is refused
    CHECK(!a32_bridge_plan(&b, "_Z2h6PPv", "v", "r", (void *)h6), "plan h6");
    memset(&c, 0, sizeof c); c.r[0] = g + 0x40; gw[0x10] = 1; gw[0x11] = 0xBBBBBBBB; c.r[13] = g + 0x1000; g_put = (void *)(uintptr_t)0x12345678;
    CHECK(!a32_bridge_call(&b, &c) && gw[0x10] == 0x12345678 && gw[0x11] == 0xBBBBBBBB, "h6 %#x %#x", gw[0x10], gw[0x11]);
    g_put = (void *)(uintptr_t)0x712345678ull;
    CHECK(a32_bridge_call(&b, &c) != NULL, "h6 above 4 GB refused");
    CHECK(!a32_bridge_plan(&b, "_Z2h7v", "p", "", (void *)h7), "plan h7");
    CHECK(a32_bridge_call(&b, &c) != NULL, "a returned pointer above 4 GB refused");
    g_put = (void *)(uintptr_t)0x1000; c.r[0] = 0;
    CHECK(!a32_bridge_call(&b, &c) && c.r[0] == 0x1000, "h7 %#x", c.r[0]);

    // with a stand-in range: a host pointer above 4 GB reaches the guest as a token there, the same each time, and comes back as itself
    uint32_t plo = a32_mem_reserve(0x10000, 0x10000);
    CHECK(plo && !a32_proxy_init(plo, 0x10000), "proxy init");
    g_put = (void *)(uintptr_t)0x712345678ull;
    CHECK(!a32_bridge_plan(&b, "_Z2h6PPv", "v", "r", (void *)h6), "plan h6");
    memset(&c, 0, sizeof c); c.r[0] = g + 0x40; gw[0x10] = 0; gw[0x11] = 0xBBBBBBBB; c.r[13] = g + 0x1000;
    CHECK(!a32_bridge_call(&b, &c) && gw[0x10] - plo < 0x10000 && gw[0x11] == 0xBBBBBBBB, "h6 token %#x", gw[0x10]);
    uint32_t tok = gw[0x10];
    CHECK(!a32_bridge_plan(&b, "_Z2h7v", "p", "", (void *)h7), "plan h7");
    CHECK(!a32_bridge_call(&b, &c) && c.r[0] == tok, "h7 token %#x, want %#x", c.r[0], tok);
    CHECK(!a32_bridge_plan(&b, "_Z2h9Pv", "v", "p", (void *)h9), "plan h9");
    memset(&c, 0, sizeof c); c.r[0] = tok; c.r[13] = g + 0x1000;
    CHECK(!a32_bridge_call(&b, &c) && got[0] == 0x712345678ull, "h9 got %#llx", (unsigned long long)got[0]);
    c.r[0] = g + 0x30;
    CHECK(!a32_bridge_call(&b, &c) && got[0] == g + 0x30, "h9 a guest pointer %#llx", (unsigned long long)got[0]);
    CHECK(!a32_bridge_plan(&b, "_Z3h10PPv", "v", "r", (void *)h10), "plan h10");
    memset(&c, 0, sizeof c); c.r[0] = g + 0x40; gw[0x10] = tok; c.r[13] = g + 0x1000;
    CHECK(!a32_bridge_call(&b, &c) && got[1] == 0x712345678ull, "h10 read %#llx", (unsigned long long)got[1]);

    // a bool comes back zero-extended from its low byte; an array of pointers after its count is widened, stand-ins resolved
    CHECK(!a32_bridge_plan(&b, "hb", "b", "", (void *)hb), "plan hb");
    memset(&c, 0, sizeof c); c.r[13] = g + 0x1000;
    CHECK(!a32_bridge_call(&b, &c) && c.r[0] == 1, "hb %#x", c.r[0]);
    CHECK(!a32_bridge_plan(&b, "hA", "v", "pwA", (void *)hA), "plan hA");
    memset(&c, 0, sizeof c); c.r[0] = g + 0x10; c.r[1] = 3; c.r[2] = g + 0x80; c.r[13] = g + 0x1000;
    gw[0x80 / 4] = g + 0x100; gw[0x84 / 4] = tok; gw[0x88 / 4] = 0; gw[0x8C / 4] = 0xEEEEEEEE;
    CHECK(!a32_bridge_call(&b, &c) && got[0] == g + 0x10 && got[1] == 3 && got[2] == g + 0x100 && got[3] == 0x712345678ull && got[4] == 0,
          "hA %#llx %llu %#llx %#llx %#llx", (unsigned long long)got[0], (unsigned long long)got[1], (unsigned long long)got[2],
          (unsigned long long)got[3], (unsigned long long)got[4]);
    c.r[2] = 0; got[2] = 1;
    CHECK(!a32_bridge_call(&b, &c) && got[1] == 3 && got[2] == 0, "hA with no array: NULL to the host");

    // a function pointer the host will call: a guest function becomes what the app's hook gives (a thunk), a stand-in its host function, NULL stays
    a32_bridge_set_fn_hook(fn_hook);
    CHECK(!a32_bridge_plan(&b, "hF", "v", "Fp", (void *)hF), "plan hF");
    memset(&c, 0, sizeof c); c.r[0] = g + 0x200; c.r[1] = g + 0x300; c.r[13] = g + 0x1000;
    CHECK(!a32_bridge_call(&b, &c) && got[0] == 0x900000000ull + g + 0x200 && got[1] == g + 0x300, "hF %#llx", (unsigned long long)got[0]);
    c.r[0] = tok;
    CHECK(!a32_bridge_call(&b, &c) && got[0] == 0x712345678ull, "hF a stand-in %#llx", (unsigned long long)got[0]);
    c.r[0] = 0;
    CHECK(!a32_bridge_call(&b, &c) && got[0] == 0, "hF NULL %#llx", (unsigned long long)got[0]);

    // a thunk: a host-callable function that hands its index and x0-x7 to a32_thunk_call and returns what it returns
    {
        typedef uint64_t (*f8)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
        CHECK(a32_thunk(A32_THUNKS) == NULL && a32_thunk(-1) == NULL, "no thunk past the last");
        uint64_t r = ((f8)a32_thunk(5))(1, 2, 3, 4, 5, 6, 7, 0x800000008ull);
        CHECK(r == 0xABCD0005u && thunk_seen[0] == 5 && thunk_seen[1] == 1 && thunk_seen[8] == 0x800000008ull, "thunk 5: %#llx idx %llu x0 %llu x7 %#llx",
              (unsigned long long)r, (unsigned long long)thunk_seen[0], (unsigned long long)thunk_seen[1], (unsigned long long)thunk_seen[8]);
        r = ((f8)a32_thunk(A32_THUNKS - 1))(9, 0, 0, 0, 0, 0, 0, 0);
        CHECK(r == 0xABCD0000u + A32_THUNKS - 1 && thunk_seen[1] == 9, "the last thunk %#llx", (unsigned long long)r);
    }

    // refused at the plan: a struct the host takes by value, a count that matches neither way, a variadic host
    CHECK(a32_bridge_plan(&b, "_ZN2nn2fs9CloseFileENS0_10FileHandleE", "v", "?", (void *)h2) != NULL, "a ? is refused");
    CHECK(a32_bridge_plan(&b, "_Z1fjjj", "v", "w", (void *)h2) != NULL, "a count mismatch is refused");
    CHECK(a32_bridge_plan(&b, "_Z1hPKcz", "w", "p.", (void *)h2) != NULL, "variadic is refused");

    printf(fails ? "FAIL %d\n" : "PASS\n", fails);
    return fails != 0;
}
