// Calls and returns through the return ring (calls.S). Results must match what the full lookup gives.
#pragma once
#include <stdint.h>

enum { CALLS = MAIN + 0x1000 };

static const char *check_calls(NxArm32 *h) {
    static const struct { uint32_t entry, a0, a1, want; } cases[] = {
        {0x00, 4, 0, 15},            // nested: ((4 + 3) * 2) + 1
        {0x04, 100, 0, 5050},        // 100 frames, past the 64-entry ring
        {0x04, 3, 0, 6},             // a short one after the deep one
        {0x08, 0, 0, 5 + 100 + 7},   // unwinding jump, then a normal call
        {0x0c, 1, 0, 3 + 60},        // blx through a register, three return forms
        {0x10, 5, 3, 1},             // flags from the callee: greater
        {0x10, 3, 5, 0},             // flags from the callee: less
        {0x10, 4, 4, 0},             // flags from the callee: equal
        {0x14, 2, 1, 6},             // blne taken: 2 + 3 + 1
        {0x14, 2, 0, 3},             // blne not taken: 2 + 1
        {0x00, 10, 0, 27},           // nested again after everything above
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        const uint32_t args[4] = {cases[i].a0, cases[i].a1, 0, 0};
        uint32_t result = 0;
        const char *err = nxhost_arm32_call(h, CALLS + cases[i].entry, args, NULL, NULL, &result);
        if (err) return err;
        if (result != cases[i].want) {
            fprintf(stderr, "calls case %u: got %u, want %u\n", i, result, cases[i].want);
            return "wrong result through calls and returns";
        }
    }
    return NULL;
}
