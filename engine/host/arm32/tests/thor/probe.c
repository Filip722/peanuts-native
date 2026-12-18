// The only guest inputs are two synthetic assets pinned at build time.
// All runtime functions come from the separately linked PN generic host.
#include "runtime.h"
#include "fixture.h"
#include <stdio.h>
#include <time.h>
#include <string.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <jni.h>
#include <android/log.h>
#define STAGE(s) __android_log_print(ANDROID_LOG_INFO, "A32Proof", "Probe15 %s", s)
#else
#define STAGE(s) ((void)0)
#endif

// Cold standalone probe, no pause or deterministic frame clock enabled.
// Bracket the three guest reads with independent monotonic samples at 19.2 MHz.
static uint64_t reference_tick(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts)) return 0;
    return (uint64_t)ts.tv_sec * 19200000u + (uint64_t)ts.tv_nsec * 19200000u / 1000000000u;
}

#ifndef __ANDROID__
// Only the preflight uses a substitute. Android links PN's guest clock.
// Synthetic fixtures only. The PN host supplies its own entropy source.
uint64_t a32_entropy64(void) { return UINT64_C(0xabcdef0123456789); }
uint64_t a32_system_tick(void) { return reference_tick(); }
#endif

enum { MAIN = 0x400000, SDK = 0x420000, DATA = 0x18000, HLE = 0x0800000c };
#include "../sync_checks.h"
#include "../integration_checks.h"

typedef struct {
    unsigned calls;
    uint32_t input;
} Trace;

static int service(void *user, NxArm32Event event, uint32_t id, uint32_t pc, uint32_t regs[4]) {
    Trace *t = user;
    if (t->calls == 0 && event == NX_A32_SVC && id == 0x42 &&
        pc == SDK + 65536 + 4 && regs[0] == t->input)
        regs[0] += 7;
    else if (t->calls == 1 && event == NX_A32_HLE && id == 3 &&
             pc == HLE && regs[0] == t->input + 7u)
        regs[0] ^= 0xa5a5a5a5u;
    else
        return 0;
    ++t->calls;
    return 1;
}

static uint32_t word(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static uint64_t counter(const uint8_t *p) {
    return ((uint64_t)word(p + 4) << 32) | word(p);
}

static int probe(const char *code, const char *small, char *out, size_t size) {
    const long page = sysconf(_SC_PAGESIZE);
    NxArm32 *host = NULL;
    const char *stage = "initialization", *err = NULL;
    unsigned passed = 0;
    uint32_t args[] = {0, SDK + 65536, HLE, MAIN + DATA}, value = 0;
    Trace trace = {0};
#define STEP(label) do { stage = label; STAGE(label); } while (0)
#define CHECK(cond) do { if (!(cond)) { err = #cond; goto fail; } } while (0)
#define REQUIRE(call) do { err = (call); if (err) goto fail; } while (0)
#define CLOSE() do { nxhost_arm32_close(host); host = NULL; } while (0)
    STEP("page layout");
    CHECK(page == 4096 || page == 16384);
    REQUIRE(nxhost_arm32_open(small, &compact, NX_A32_INSPECT, &host));
    CLOSE();
    const char *layout = nxhost_arm32_open(small, &compact, NX_A32_EXECUTE, &host);
    if (page == 4096) {
        if (layout) { err = layout; goto fail; }
        CHECK(host != NULL);
    } else {
        CHECK(layout && !strcmp(layout, "writable segment shares a read-only page") && !host);
    }
    CLOSE();
    STEP("cache pin and inspection");
    NxArm32Pin changed = trusted;
    changed.digest[0] ^= 1;
    CHECK(nxhost_arm32_open(code, &changed, NX_A32_INSPECT, &host) && !host);
    REQUIRE(nxhost_arm32_open(code, &trusted, NX_A32_INSPECT, &host));
    CHECK(nxhost_arm32_call(host, MAIN + 64, args, service, &trace, &value) && !trace.calls);
    CLOSE();
    STEP("linked module layout");
    REQUIRE(nxhost_arm32_open(code, &trusted, NX_A32_EXECUTE, &host));
    const NxArm32Module *main = nxhost_arm32_module(host, 0);
    const NxArm32Module *sdk = nxhost_arm32_module(host, 1);
    CHECK(main && sdk && !nxhost_arm32_module(host, 2));
    CHECK(main->base == MAIN && sdk->base == SDK && main->image_bytes >= DATA + 128);
    CHECK(word(main->image + DATA) == SDK + DATA + 4 && word(main->image + DATA + 124) == MAIN);
    CHECK(nxhost_arm32_call(host, MAIN + 65, args, service, &trace, &value));
    STEP("cross-module dispatch");
    const uint32_t cases[] = {0, 1, 11, 0x7fffffffu, 0x80000000u, 0xfffffff9u, 0xfffffffeu, 0xffffffffu};
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        trace = (Trace){0, cases[i]};
        args[0] = cases[i];
        REQUIRE(nxhost_arm32_call(host, MAIN + 64, args, service, &trace, &value));
        CHECK(trace.calls == 2 && value == (((cases[i] + 7u) ^ 0xa5a5a5a5u) + 1u));
        CHECK(word(main->image + DATA + 4) == value);
        ++passed;
    }
    STEP("TLS access");
    args[0] = 0x12345678;
    REQUIRE(nxhost_arm32_call(host, MAIN + 0x70, args, NULL, NULL, &value));
    CHECK(value == args[0]);
    STEP("CNTPCT + GetSystemTick + CNTVCT");
    uint32_t tick_args[4] = {0x11223344, 0x55667788, MAIN + DATA + 96, 0xc0decafe};
    uint64_t first = 0, last = 0;
    for (unsigned i = 0; i < 8; ++i) {
        if (i == 4) {
            struct timespec delay = {0, 2000000};
            CHECK(!nanosleep(&delay, NULL));
        }
        uint64_t before = reference_tick();
        REQUIRE(nxhost_arm32_call(host, MAIN + 0x100, tick_args, NULL, NULL, &value));
        uint64_t after = reference_tick();
        const uint8_t *saved = main->image + DATA + 96;
        uint64_t physical = counter(saved);
        uint64_t svc = counter(saved + 8);
        uint64_t virt = counter(saved + 16);
        CHECK(before && last <= physical && before <= physical);
        CHECK(physical <= svc && svc <= virt && virt <= after);
        CHECK(value == word(saved + 8) && word(saved + 24) == tick_args[3]);
        if (!i) first = physical;
        last = virt;
    }
    CHECK(last > first);
    STEP("initial thread queries and isolation");
    REQUIRE(check_threads(host, code, &trusted));
    STEP("worker creation, start and exit");
    REQUIRE(check_workers(host));
    STEP("parent trap and worker join");
    REQUIRE(check_parent_trap(host));
    CHECK(nxhost_arm32_call(host, MAIN + 64, args, service, &trace, &value));
    CLOSE();
    STEP("persistent workers and synchronization");
    REQUIRE(nxhost_arm32_open(code, &trusted, NX_A32_EXECUTE, &host));
    REQUIRE(check_sync(host));
    STEP("interrupt blocked workers and join");
    uint64_t begin = test_ns();
    CLOSE();
    CHECK(test_ns() - begin < 2000000000);
    STEP("heap, memory queries, permissions and mapped worker stack");
    REQUIRE(nxhost_arm32_open(code, &trusted, NX_A32_EXECUTE, &host));
    REQUIRE(check_memory(host));
    CLOSE();
    STEP("paired hosts, mapped stacks, callback isolation and teardown");
    REQUIRE(check_integration(code, &trusted, 3));
    STEP("fresh instance");
    REQUIRE(nxhost_arm32_open(code, &trusted, NX_A32_EXECUTE, &host));
    main = nxhost_arm32_module(host, 0);
    CHECK(main && !word(main->image + DATA + 4));
    REQUIRE(check_cookies(host, 0, 1));
    const char *trap = nxhost_arm32_call(host, MAIN + 64, args, NULL, NULL, &value);
    CHECK(trap && !strcmp(trap, "unhandled ARM32 SVC"));
    CLOSE();
    snprintf(out, size, "PASS Probe15 %u/8 | PN libnxhost.so | page %ld | 4 GiB window | "
             "3 paired rounds + 48 workers + callback isolation | "
             "heap + permissions + mapped stack + copy-back | "
             "CNTPCT + GetSystemTick + CNTVCT 8/8 | thread queries 16/16 | isolated TLS + stacks | "
             "workers 2/2 + parent trap join | persistent wait + cancel + sleep + reuse + shutdown | "
             "2 NSOs + relocations | mock SVC + HLE | bad pin refused | "
             "fallback trapped | clean reload", passed, page);
    return 0;
fail:
    CLOSE();
    snprintf(out, size, "FAIL Probe15 %u/8 | page %ld | %s | %s", passed, page, stage, err);
    return 1;
}

#ifdef __ANDROID__
JNIEXPORT jstring JNICALL Java_dev_pnprobe_a32_MainActivity_test(JNIEnv *env, jclass type,
                                                                jstring code, jstring small) {
    (void)type;
    const char *c = (*env)->GetStringUTFChars(env, code, NULL);
    if (!c) return NULL;
    const char *s = (*env)->GetStringUTFChars(env, small, NULL);
    char result[512];
    if (s) {
        probe(c, s, result, sizeof result);
        (*env)->ReleaseStringUTFChars(env, small, s);
    }
    (*env)->ReleaseStringUTFChars(env, code, c);
    return s ? (*env)->NewStringUTF(env, result) : NULL;
}
#else
int main(void) {
    char result[512];
    int status = probe("code/arm32.pack", "compact/arm32.pack", result, sizeof result);
    puts(result);
    return status;
}
#endif
