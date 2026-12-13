// Only the fixture pinned when the test executable was compiled may be run.
#include "runtime.h"
#include "fixture.h"
#include "../../../peanuts/import/nx_crypto.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { MAIN = 0x400000, SDK = 0x420000, ENTRY = MAIN + 64, HLE = 0x0800000c, DATA = 0x18000 };
static uint32_t args[4] = {0, SDK + 65536, HLE, MAIN + DATA};
static NxArm32 *host;
static unsigned calls;

static uint32_t word(const uint8_t *p) {
    uint32_t value;
    memcpy(&value, p, 4);
    return value;
}

static int service(void *user, NxArm32Event event, uint32_t id, uint32_t pc, uint32_t regs[4]) {
    assert(user == &calls);
    if (event == NX_A32_SVC) {
        assert(!calls && id == 0x42 && pc == args[1] + 4 && regs[0] == args[0]);
        uint32_t out;
        assert(nxhost_arm32_call(host, ENTRY, args, NULL, NULL, &out));
        regs[0] += 7;
    } else {
        assert(calls == 1 && id == 3 && pc == HLE && regs[0] == args[0] + 7u);
        regs[0] ^= 0xa5a5a5a5u;
    }
    ++calls;
    return 1;
}

static void open_fixture(const char *path, NxArm32Mode mode) {
    const char *err = nxhost_arm32_open(path, &trusted, mode, &host);
    if (err) fprintf(stderr, "%s\n", err);
    assert(!err && host);
}

static void reject(const char *path, const NxArm32Pin *pin) {
    NxArm32 *bad = host;
    assert(nxhost_arm32_open(path, pin, NX_A32_INSPECT, &bad) && !bad);
}

static void damaged(const char *path) {
    FILE *f = fopen(path, "rb");
    assert(f && !fseek(f, 0, SEEK_END));
    size_t n = ftell(f);
    assert(n > 70000 && n < (2u << 20));
    rewind(f);
    uint8_t *buf = malloc(n);
    assert(buf && fread(buf, 1, n, f) == n);
    fclose(f);
    NxArm32Pin pin = trusted;
    // Recompute both digests in this test to reach structural checks.
    size_t record = 100 + 161;
    size_t index = record + 60 + word(buf + record + 32);
    size_t offsets[] = {0, 8, 12, 16, 20, 24, 32, 36, 68, 100, 244, record, record + 16,
                        record + 32, record + 36, record + 40, record + 44, record + 48,
                        record + 52, record + 56, index, index + 16, index + 16 + 0x10040};
    for (unsigned i = 0; i < sizeof offsets / sizeof *offsets; ++i) {
        size_t at = offsets[i];
        buf[at] ^= 1;
        nx_sha256(buf, n - 32, buf + n - 32);
        nx_sha256(buf, n, pin.digest);
        f = fopen("invalid.pack", "wb");
        assert(f && fwrite(buf, 1, n, f) == n && !fclose(f));
        reject("invalid.pack", &pin);
        buf[at] ^= 1;
    }
    buf[n - 40] ^= 1;
    nx_sha256(buf, n - 32, buf + n - 32);
    f = fopen("invalid.pack", "wb");
    assert(f && fwrite(buf, 1, n, f) == n && !fclose(f));
    reject("invalid.pack", &trusted); // code corruption with a fresh trailer
    assert(!remove("invalid.pack"));
    free(buf);
    puts("PASS structural rejections and independently pinned code");
}

int main(void) {
    const char *path = "code/arm32.pack";
    uint32_t result = 0;
    assert(!nxhost_arm32_open("compact/arm32.pack", &compact, NX_A32_INSPECT, &host));
    nxhost_arm32_close(host);
    const char *layout = nxhost_arm32_open("compact/arm32.pack", &compact, NX_A32_EXECUTE, &host);
    if (sysconf(_SC_PAGESIZE) == 16384)
        assert(layout && !strcmp(layout, "writable segment shares a read-only page") && !host);
    else
        assert(!layout && host);
    nxhost_arm32_close(host);
    open_fixture(path, NX_A32_INSPECT);
    assert(nxhost_arm32_call(host, ENTRY, args, service, &calls, &result));
    assert(!nxhost_arm32_module(host, 2));
    damaged(path);
    nxhost_arm32_close(host);
    open_fixture(path, NX_A32_EXECUTE);
    const NxArm32Module *m = nxhost_arm32_module(host, 0);
    assert(m && m->base == MAIN && m->text_bytes == 0x10040 && m->fallback);
    assert(word(m->image + DATA) == SDK + DATA + 4 && word(m->image + DATA + 124) == MAIN);
    uint32_t invalid[] = {0, ENTRY + 1, MAIN + m->text_bytes, MAIN + DATA, HLE, 0xfffffffcu};
    for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; ++i)
        assert(nxhost_arm32_call(host, invalid[i], args, NULL, NULL, &result));
    uint32_t inputs[] = {0, 1, 11, 0x7fffffffu, 0x80000000u, 0xfffffff9u, 0xfffffffeu, 0xffffffffu};
    for (unsigned i = 0; i < sizeof inputs / sizeof *inputs; ++i) {
        args[0] = inputs[i];
        calls = 0;
        assert(!nxhost_arm32_call(host, ENTRY, args, service, &calls, &result));
        assert(calls == 2 && result == (((args[0] + 7u) ^ 0xa5a5a5a5u) + 1u));
        assert(word(m->image + DATA + 4) == result);
    }
    args[0] = 0x12345678u;
    assert(!nxhost_arm32_call(host, MAIN + 0x70, args, NULL, NULL, &result));
    assert(result == args[0]);
    puts("PASS 8/8 ARM32 pack dispatch, second directory slot, stack, TLS, writable data, SVC and HLE");
    nxhost_arm32_close(host);
    for (unsigned i = 0; i < 5; ++i) {
        open_fixture(path, NX_A32_EXECUTE);
        assert(!word(nxhost_arm32_module(host, 0)->image + DATA + 4));
        calls = 0;
        args[1] = i == 1 ? MAIN + DATA : SDK + 65536;
        args[2] = i == 2 ? HLE + 1 : i == 3 ? 0x08040000u : HLE;
        const char *err = nxhost_arm32_call(host, i == 4 ? MAIN + 96 : ENTRY, args,
                                            i == 0 ? NULL : service, &calls, &result);
        const char *errors[] = {"unhandled ARM32 SVC", "bad ARM32 branch target", "bad ARM32 HLE address",
                                "bad ARM32 HLE address", "unsupported ARM32 instruction"};
        assert(err && !strcmp(err, errors[i]));
        assert(!strcmp(nxhost_arm32_call(host, ENTRY, args, NULL, NULL, &result), "discard trapped ARM32 instance"));
        nxhost_arm32_close(host);
    }
    puts("PASS trapped services, bad targets, fallback, teardown and reload");
}
