// Shared by the standalone tests and the Thor probe. Use a fresh host.
#pragma once
#include "worker_checks.h"
#include <time.h>

static uint64_t test_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static const char *check_sync(NxArm32 *h) {
    const NxArm32Module *m = nxhost_arm32_module(h, 0);
    if (!m || m->image_bytes < DATA + 640) return "missing synchronization outputs";
    const uint8_t *out = m->image + DATA + 128;
#define RUN(call) do { const char *error = (call); if (error) return error; } while (0)
    // Thread A waits with no targets. B waits for A. C remains dormant.
    RUN(worker_call(h, CREATE, 30, PARK, OUTPUT, TOP, 0));
    RUN(worker_call(h, CREATE, 31, WAIT_PEER, OUTPUT + 64, TOP + STEP_BYTES, 0));
    RUN(worker_call(h, CREATE, 32, WORKER, OUTPUT + 128, TOP + 2*STEP_BYTES, 0));
    RUN(worker_call(h, START_PAIR, 0x1002, 0x1003, 0, 0, 0));
    RUN(worker_call(h, WAIT_PAIR, 0, 0x1002, 0x1003, 0, 0xea01));
    uint64_t start = test_ns();
    RUN(worker_call(h, WAIT, 1000000, OUTPUT, 1, 0, 0xea01));
    if (test_ns() - start < 1000000) return "early wait timeout";
    RUN(worker_call(h, CANCEL, 0x1002, 0, 0, 0, 0));
    RUN(worker_call(h, WAIT_PAIR, 2000000000, 0x1004, 0x1003, 0, 1u << 16));
    const uint32_t first[] = {0x1002, 0xec01, 0xea01};
    const uint32_t second[] = {0x1003, 0, 0, 1};
    if (memcmp(out, first, sizeof first) || memcmp(out + 64, second, sizeof second))
        return "cancellation or peer completion mismatch";
    RUN(worker_call(h, WAIT_PAIR, 0, 0x1003, 0x1002, 0, 0));
    RUN(worker_call(h, WAIT_PAIR, 0, 0x1003, 0x1003, 0, 0));
    RUN(worker_call(h, WAIT_PAIR, 0, 0x1003, 0x9999, 0, 0xe401));
    RUN(worker_call(h, WAIT, 0, 0xfffffffc, 2, 0, 0xe601));
    RUN(worker_call(h, WAIT, 0, MAIN + DATA + 636, 2, 0, 0xe601));
    RUN(worker_call(h, WAIT, 0, OUTPUT + 1, 1, 0, 0xe601));
    RUN(worker_call(h, WAIT, 0, OUTPUT, 65, 0, 0xee01));
    RUN(worker_call(h, WAIT, 0, 0, 0, 0, 0xea01));

    // Closing A invalidates the public handle. Reuse its storage with
    // a fresh handle and ensure the old handle cannot reach the replacement.
    RUN(worker_call(h, CLOSE_HANDLE, 0x1002, 0, 0, 0, 0));
    RUN(worker_call(h, CLOSE_HANDLE, 0x1002, 0, 0, 0, 0xe401));
    RUN(worker_call(h, CREATE, 33, WORKER, OUTPUT + 192, TOP, 0));
    RUN(worker_call(h, WAIT, 0, OUTPUT, 1, 0, 0xe401));
    RUN(worker_call(h, START, 0x1002, 0, 0, 0, 0xe401));
    RUN(worker_call(h, CANCEL, 0x1002, 0, 0, 0, 0xe401));
    RUN(worker_call(h, START, 0x1005, 0, 0, 0, 0));
    RUN(wait_one(h, OUTPUT + 192));
    const uint32_t replacement[] = {0x1005, TOP, 0x0a004000, 0, 0, 0, 0x55};
    if (memcmp(out + 192, replacement, sizeof replacement)) return "worker slot reuse mismatch";

    start = test_ns();
    RUN(worker_call(h, SLEEP, 1000000, 0, 0, 0, 0));
    if (test_ns() - start < 1000000) return "early sleep return";
    RUN(worker_call(h, SLEEP, 0, 0, 0, 0, 0));
    RUN(worker_call(h, SLEEP, UINT32_MAX, UINT32_MAX, 0, 0, 0));
    RUN(worker_call(h, SLEEP, UINT32_MAX - 1, UINT32_MAX, 0, 0, 0));

    // Leave a long sleeper and an indefinite waiter for instance close.
    RUN(worker_call(h, CREATE, 30, LONG_SLEEP, OUTPUT + 256, TOP + 3*STEP_BYTES, 0));
    RUN(worker_call(h, CREATE, 30, PARK_FOREVER, OUTPUT + 320, TOP + 4*STEP_BYTES, 0));
    RUN(worker_call(h, START_PAIR, 0x1006, 0x1007, 0, 0, 0));
    RUN(worker_call(h, WAIT_PAIR, 1000000, 0x1006, 0x1007, 0, 0xea01));
    RUN(worker_call(h, CLOSE_HANDLE, 0x1006, 0, 0, 0, 0));
    RUN(worker_call(h, CLOSE_HANDLE, 0x1007, 0, 0, 0, 0));
#undef RUN
    return NULL;
}
