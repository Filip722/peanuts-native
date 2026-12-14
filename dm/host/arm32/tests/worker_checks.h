// Synthetic A32 calls shared by the Mac test and Android probe.
#pragma once
#include "thread_checks.h"
#include <string.h>

enum {
    WAIT = MAIN + 0x500, CANCEL = MAIN + 0x510, CLOSE_HANDLE = MAIN + 0x520,
    SLEEP = MAIN + 0x530, WAIT_PAIR = MAIN + 0x540, PARK = MAIN + 0x560,
    WAIT_PEER = MAIN + 0x590, LONG_SLEEP = MAIN + 0x5c0, PARK_FOREVER = MAIN + 0x5d0,
    CREATE = MAIN + 0x400, START = MAIN + 0x420, START_TRAP = MAIN + 0x430,
    START_PAIR = MAIN + 0x440, EXIT_THREAD = MAIN + 0x460,
    RETURN_ONLY = MAIN + 0x470, WORKER = MAIN + 0x480,
    OUTPUT = MAIN + DATA + 128, TOP = 0x10400000, STEP_BYTES = 0x200000
};

static const char *worker_call(NxArm32 *h, uint32_t pc, uint32_t a, uint32_t b, uint32_t c,
                               uint32_t d, uint32_t expected) {
    const uint32_t args[4] = {a, b, c, d};
    uint32_t value;
    const char *err = nxhost_arm32_call(h, pc, args, NULL, NULL, &value);
    if (err) return err;
    return value == expected ? NULL : "unexpected worker SVC result";
}

static const char *wait_one(NxArm32 *h, uint32_t addr) {
    return worker_call(h, WAIT, 2000000000, addr, 1, 0, 0);
}

static const char *check_workers(NxArm32 *h) {
    const NxArm32Module *m = nxhost_arm32_module(h, 0);
    if (!m || m->image_bytes < DATA + 256) return "missing worker results";
    const uint8_t *out = m->image + DATA + 128;
    const char *err = worker_call(h, CREATE, 0xfffe0021u, WORKER, OUTPUT, TOP, 0);
    if (!err) err = worker_call(h, CREATE, 0x10012, WORKER, OUTPUT + 64, TOP + STEP_BYTES, 0);
    if (err) return err;
    uint32_t first[12] = {0x1002}, second[12] = {0x1003};
    if (memcmp(out, first, sizeof first) || memcmp(out + 64, second, sizeof second))
        return "worker ran before StartThread or wrong handle";
    // The owner starts both before returning. Read only after both completion waits.
    err = worker_call(h, START_PAIR, first[0], second[0], 0, 0, 0);
    if (!err) err = wait_one(h, OUTPUT);
    if (!err) err = wait_one(h, OUTPUT + 64);
    if (err) return err;
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t arg = OUTPUT + 64*i;
        const uint32_t expected[] = {
            0x1002 + i, TOP + i*STEP_BYTES, 0x0a004000 + i*16384, 0, 0, 0,
            0x52 + i, 0, i ? 18u : 33u, i ? 1u : 2u, arg, ~arg
        };
        if (memcmp(out + 64*i, expected, sizeof expected)) return "worker context mismatch";
    }
    err = worker_call(h, START, first[0], 0, 0, 0, 0xfa01);
    if (!err) err = worker_call(h, START, 0x1004, 0, 0, 0, 0xe401);
    if (!err) err = worker_call(h, MAIN + 0x300, MAIN + DATA + 96, second[0], 0, 0, 0);
    const uint32_t child_id[] = {0, 0x53, 0};
    if (!err && memcmp(m->image + DATA + 96, child_id, sizeof child_id))
        return "worker handle lost after exit";
    if (!err) err = check_cookies(h, 1, 2);
    return err;
}

// A trap in the parent must still join its child before exposing module data.
static const char *check_parent_trap(NxArm32 *h) {
    const char *err = worker_call(h, CREATE, 30, WORKER, OUTPUT + 128, TOP + 2*STEP_BYTES, 0);
    if (err) return err;
    err = worker_call(h, START_TRAP, 0x1004, 0, 0, 0, 0);
    if (!err || strcmp(err, "unsupported ARM32 instruction")) return "missing parent trap";
    const NxArm32Module *m = nxhost_arm32_module(h, 0);
    const uint32_t expected[] = {OUTPUT + 128, ~(uint32_t)(OUTPUT + 128)};
    if (!m || m->image_bytes < DATA + 304 ||
        memcmp(m->image + DATA + 296, expected, sizeof expected)) return "parent missed worker join";
    return NULL;
}
