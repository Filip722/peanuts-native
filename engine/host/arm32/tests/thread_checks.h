// Shared by the standalone runtime test and the Android JNI probe.
#pragma once
#include "runtime.h"
#include <string.h>

static const char *check_queries(NxArm32 *h) {
    const NxArm32Module *m = nxhost_arm32_module(h, 0);
    if (!m || m->image_bytes < DATA + 112) return "missing thread result area";
    const uint32_t handles[] = {0xffff8000u, 0x1001, 0, 0x1002, 0xffff8001u};
    const uint32_t a = 0x11223344, b = 0x55667788, c = 0xc0decafe;
    for (unsigned i = 0; i < sizeof handles / sizeof *handles; ++i) {
        uint32_t handle = handles[i];
        int valid = i < 2;
        uint32_t status = valid ? 0 : 0xe401;
        const uint32_t expected[][4] = {
            {status, valid ? 0x51u : 0, 0, c},
            {status, valid ? 37u : 0, b, c},
            {status, valid ? 2u : 0, valid ? 4u : 0, 0},
            {2, a, b, c},
        };
        const char *names[] = {"GetThreadId", "GetThreadPriority", "GetThreadCoreMask",
                               "GetCurrentProcessorNumber"};
        for (unsigned j = 0; j < (i ? 3u : 4u); ++j) {
            uint32_t args[4] = {MAIN + DATA + 96, j < 2 ? handle : a, j == 2 ? handle : b, c};
            uint32_t result;
            const char *err = nxhost_arm32_call(h, MAIN + 0x300 + 32*j, args, NULL, NULL, &result);
            if (err) return err;
            if (result != expected[j][0] ||
                memcmp(m->image + DATA + 96, expected[j], sizeof expected[j])) return names[j];
        }
    }
    return NULL;
}

static const char *check_cookies(NxArm32 *h, uint32_t previous, uint32_t next) {
    uint32_t args[] = {MAIN + DATA + 96, next, 0, 0}, result;
    const uint32_t expected[] = {previous, previous ? ~previous : 0};
    const char *err = nxhost_arm32_call(h, MAIN + 0x3c0, args, NULL, NULL, &result);
    if (err) return err;
    const NxArm32Module *m = nxhost_arm32_module(h, 0);
    if (!m || m->image_bytes < DATA + 104 ||
        memcmp(m->image + DATA + 96, expected, sizeof expected)) return "TLS or stack cookie mismatch";
    return NULL;
}

static const char *check_threads(NxArm32 *h, const char *path, const NxArm32Pin *pin) {
    const char *err = check_queries(h);
    if (!err) err = check_cookies(h, 0, 0x12345678);
    NxArm32 *other = NULL;
    if (!err) err = nxhost_arm32_open(path, pin, NX_A32_EXECUTE, &other);
    if (!err) err = check_cookies(other, 0, 0xaabbccdd);
    if (!err) err = check_cookies(h, 0x12345678, 0x98765432);
    if (!err) err = check_cookies(other, 0xaabbccdd, 1);
    nxhost_arm32_close(other);
    if (!err) err = check_cookies(h, 0x98765432, 1);
    return err;
}
