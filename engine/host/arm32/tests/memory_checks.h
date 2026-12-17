// Run on a fresh synthetic instance on both native host page sizes.
#pragma once
#include "worker_checks.h"
#include <unistd.h>

enum {
    HEAP_SIZE = MAIN + 0x600, PERMISSION = MAIN + 0x610, MOVE = MAIN + 0x620,
    UNMOVE = MAIN + 0x630, QUERY = MAIN + 0x640, STORE = MAIN + 0x650,
    LOAD = MAIN + 0x660, HEAP = 0x30000000, UNIT = 2 << 20, BLOCK_BYTES = 16384,
    INFO = OUTPUT + 384, DEST = TOP - BLOCK_BYTES
};

static int region(NxArm32 *h, uint32_t addr, uint32_t base, uint32_t size,
                  uint32_t type, uint32_t attr, uint32_t perm) {
    const uint32_t expected[10] = {base, 0, size, 0, type, attr, perm, 0, 0, 0};
    if (worker_call(h, QUERY, INFO, UINT32_MAX, addr, 0, 0)) return 0;
    const NxArm32Module *m = nxhost_arm32_module(h, 0);
    return m && m->image_bytes >= INFO - MAIN + sizeof expected &&
           !memcmp(m->image + INFO - MAIN, expected, sizeof expected);
}

static const char *check_memory(NxArm32 *h) {
    uint32_t page = (uint32_t)sysconf(_SC_PAGESIZE);
    const uint32_t src = HEAP + UNIT, mark = 0xabcdef01u;
#define CALL(pc,a,b,c,want) do { \
    const char *err = worker_call(h, pc, a, b, c, 0, want); \
    if (err) return "memory test " #pc " " #a " " #b " " #c; \
} while (0)
    CALL(HEAP_SIZE, 0, UNIT + 1, 0, 0xca01);
    CALL(HEAP_SIZE, 0, 0xd0000000u, 0, 0xd001);
    CALL(HEAP_SIZE, 0, 0xce000000u, 0, 0x10801);
    CALL(HEAP_SIZE, 0, UNIT, 0, HEAP);
    CALL(STORE, HEAP, 0x1001, 0, 0x1001);
    CALL(HEAP_SIZE, 0, 2*UNIT, 0, HEAP);
    CALL(LOAD, HEAP, 0, 0, 0x1001);
    if (!region(h, src, HEAP, 2*UNIT, 5, 0, 3)) return "grown heap extent";

    // Native page protection, including the 4K vs 16K granularity check.
    CALL(PERMISSION, HEAP, 0, 1, 0xca01);
    CALL(PERMISSION, HEAP + 1, page, 1, 0xcc01);
    CALL(PERMISSION, HEAP, page, 2, 0xd801);
    CALL(PERMISSION, HEAP, page, 7, 0xd801);
    CALL(PERMISSION, HEAP, 4096, 1, page == 4096 ? 0 : 0xd401);
    CALL(PERMISSION, HEAP, page, 1, 0);
    if (!region(h, HEAP, HEAP, page, 5, 0, 1)) return "read-only heap page";
    CALL(LOAD, HEAP, 0, 0, 0x1001);
    CALL(WAIT, 0, HEAP, 1, 0xea01);
    CALL(QUERY, HEAP, 0, HEAP, 0xe601);
    CALL(PERMISSION, HEAP, page, 0, 0);
    CALL(WAIT, 0, HEAP, 1, 0xe601);
    CALL(PERMISSION, HEAP, page, 3, 0);
    CALL(PERMISSION, HEAP + page, page, 1, 0);
    CALL(QUERY, HEAP + page - 4, 0, HEAP, 0xe601);
    CALL(PERMISSION, HEAP + page, page, 3, 0);
    CALL(QUERY, HEAP + page - 4, 0, HEAP, 0);
    CALL(LOAD, HEAP + page - 4, 0, 0, HEAP);
    CALL(QUERY, MAIN, 0, HEAP, 0xe601);
    CALL(QUERY, MAIN + DATA + 604, 0, HEAP, 0xe601);
    CALL(QUERY, 0xfffffffcu, 0, HEAP, 0xe601);
    CALL(QUERY, HEAP + 2*UNIT - 36, 0, HEAP, 0xe601);

    // Move a heap block, adopt it as a worker stack, then copy it back.
    CALL(STORE, src, mark, 0, mark);
    CALL(MOVE, DEST, src, 0, 0xca01);
    CALL(MOVE, DEST, src + 1, BLOCK_BYTES, 0xcc01);
    CALL(MOVE, 0x10104000, src, BLOCK_BYTES, 0xd401);
    CALL(MOVE, 0x20000000, src, BLOCK_BYTES, 0xdc01);
    CALL(MOVE, DEST, 0xffffc000u, BLOCK_BYTES, 0xd401);
    CALL(MOVE, DEST, src, 4096, page == 4096 ? 0 : 0xd401);
    if (page == 4096) {
        CALL(LOAD, DEST, 0, 0, mark);
        CALL(UNMOVE, DEST, src, 4096, 0);
    }
    CALL(MOVE, DEST, src, BLOCK_BYTES, 0);
    CALL(LOAD, DEST, 0, 0, mark);
    if (!region(h, src, src, BLOCK_BYTES, 5, 1, 0) ||
        !region(h, TOP - 1, DEST, BLOCK_BYTES, 11, 0, 3)) return "borrowed page or mapped stack";
    CALL(WAIT, 0, src, 1, 0xe601);
    CALL(PERMISSION, src, BLOCK_BYTES, 3, 0xd401);
    CALL(HEAP_SIZE, 0, UNIT, 0, 0xd401);
    CALL(MOVE, DEST, HEAP, BLOCK_BYTES, 0xd401);
    CALL(MOVE, TOP, src, BLOCK_BYTES, 0xd401);
    CALL(UNMOVE, DEST, HEAP, BLOCK_BYTES, 0xd401);
    CALL(CREATE, 33, WORKER, OUTPUT, 0xcc01); // stack top zero
    const char *err = worker_call(h, CREATE, 33, WORKER, OUTPUT, TOP, 0);
    if (err) return err;
    CALL(UNMOVE, DEST, src, BLOCK_BYTES, 0xd401);
    CALL(START, 0x1002, 0, 0, 0);
    if (wait_one(h, OUTPUT)) return "mapped stack worker did not exit";
    CALL(CLOSE_HANDLE, 0x1002, 0, 0, 0);
    CALL(UNMOVE, DEST, src, BLOCK_BYTES, 0);
    CALL(LOAD, src, 0, 0, mark);
    CALL(LOAD, src + BLOCK_BYTES - 256, 0, 0, OUTPUT);
    CALL(WAIT, 0, DEST, 1, 0xe601);
    CALL(UNMOVE, DEST, src, BLOCK_BYTES, 0xd401);

    CALL(PERMISSION, src, page, 1, 0);
    CALL(HEAP_SIZE, 0, UNIT, 0, HEAP);
    CALL(WAIT, 0, src, 1, 0xe601);
    CALL(HEAP_SIZE, 0, 2*UNIT, 0, HEAP);
    CALL(LOAD, src, 0, 0, 0);
    CALL(LOAD, HEAP, 0, 0, 0x1001);
    // Even an unrelated blocked worker can resume and touch the heap.
    // Do not revoke access until the owner has synchronized with it.
    err = worker_call(h, CREATE, 33, PARK, OUTPUT, TOP, 0);
    if (err) return err;
    CALL(START, 0x1003, 0, 0, 0);
    CALL(HEAP_SIZE, 0, 0, 0, 0xfa01);
    CALL(PERMISSION, HEAP, page, 0, 0xfa01);
    CALL(LOAD, HEAP, 0, 0, 0x1001);
    CALL(CANCEL, 0x1003, 0, 0, 0);
    if (wait_one(h, OUTPUT)) return "worker did not release memory";
    CALL(HEAP_SIZE, 0, 0, 0, HEAP);
    CALL(WAIT, 0, HEAP, 1, 0xe601);
#undef CALL
    return NULL;
}
