// Two instances share guest addresses and handles, but no writable state.
#pragma once
#include "memory_checks.h"
#include <pthread.h>
#ifdef __APPLE__
#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif

enum { INTEGRATION = MAIN + 0x700, SLOTS = 8 };

typedef struct {
    pthread_t owner;
    uint32_t tag;
    unsigned calls;
} CallbackScope;

static int scoped_service(void *user, NxArm32Event event, uint32_t id, uint32_t pc,
                          uint32_t regs[4]) {
    CallbackScope *s = user;
    if (!pthread_equal(pthread_self(), s->owner)) return 0;
    unsigned call = s->calls++;
    if (!call && event == NX_A32_SVC && id == 0x42 && pc == SDK + 65536 + 4 &&
        regs[0] == s->tag)
        regs[0] += 7;
    else if (call == 1 && event == NX_A32_HLE && id == 3 && pc == HLE &&
             regs[0] == s->tag + 7)
        regs[0] += s->tag;
    else
        return 0;
    return 1;
}

static const char *check_scope(NxArm32 *h, CallbackScope *s) {
    const uint32_t args[] = {s->tag, SDK + 65536, HLE, MAIN + DATA};
    uint32_t result;
    const char *err = nxhost_arm32_call(h, MAIN + 64, args, scoped_service, s, &result);
    if (err) return err;
    if (s->calls != 2 || result != 2u*s->tag + 8)
        return "incorrect owner callback or return value";
    return NULL;
}

static const char *start_group(NxArm32 *h, uint32_t tag) {
    const char *err = worker_call(h, HEAP_SIZE, 0, UNIT, 0, 0, HEAP);
    for (unsigned i = 0; !err && i < SLOTS; ++i) {
        uint32_t record = OUTPUT + 64*i, top = TOP + STEP_BYTES*i;
        err = worker_call(h, MOVE, top - BLOCK_BYTES, HEAP + BLOCK_BYTES*i, BLOCK_BYTES, 0, 0);
        if (!err) err = worker_call(h, STORE, record + 48, tag + i, 0, 0, tag + i);
        if (!err) err = worker_call(h, CREATE, 33, INTEGRATION, record, top, 0);
    }
    for (unsigned i = 0; !err && i < SLOTS; i += 2)
        err = worker_call(h, START_PAIR, 0x1002 + i, 0x1003 + i, 0, 0, 0);
    if (!err) err = worker_call(h, HEAP_SIZE, 0, 0, 0, 0, 0xfa01);
    return err;
}

static const char *finish_group(NxArm32 *h, uint32_t tag) {
    // Every handle should still be live after the peer's shutdown.
    for (unsigned i = 0; i < SLOTS; i += 2) {
        const char *err = worker_call(h, WAIT_PAIR, 0, 0x1002 + i, 0x1003 + i, 0, 0xea01);
        if (err) return err;
    }
    for (unsigned n = SLOTS; n; --n) {
        const char *err = worker_call(h, CANCEL, 0x1002 + n - 1, 0, 0, 0, 0);
        if (err) return err;
    }
    for (unsigned i = 0; i < SLOTS; ++i) {
        const char *err = wait_one(h, OUTPUT + 64*i);
        if (err) return err;
    }
    const NxArm32Module *m = nxhost_arm32_module(h, 0);
    if (!m || m->image_bytes < DATA + 128 + 64*SLOTS) return "missing integration results";
    for (unsigned i = 0; i < SLOTS; ++i) {
        const uint32_t expected[] = {0x1002 + i, 0xec01, tag + i, tag + i,
                                     0x0a004000 + i*BLOCK_BYTES, 0x52 + i};
        if (memcmp(m->image + DATA + 128 + 64*i, expected, sizeof expected))
            return "worker stack, TLS, cancellation or ID mismatch";
        const char *err = worker_call(h, CLOSE_HANDLE, 0x1002 + i, 0, 0, 0, 0);
        if (err) return err;
    }
    for (unsigned i = 0; i < SLOTS; ++i) {
        uint32_t src = HEAP + BLOCK_BYTES*i;
        const char *err = worker_call(h, UNMOVE, DEST + STEP_BYTES*i, src, BLOCK_BYTES, 0, 0);
        if (!err) err = worker_call(h, LOAD, src + BLOCK_BYTES - 256, 0, 0, 0, tag + i);
        if (err) return err;
    }
    return worker_call(h, HEAP_SIZE, 0, 0, 0, 0, HEAP);
}

static const char *close_group(NxArm32 *h) {
#ifdef __APPLE__
    const NxArm32Module *m = nxhost_arm32_module(h, 0);
    mach_vm_address_t base = (uintptr_t)m->image - m->base;
#endif
    nxhost_arm32_close(h);
#ifdef __APPLE__
    // The next native region must be beyond the entire former guest window.
    mach_vm_address_t next = base;
    mach_vm_size_t size;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t obj = MACH_PORT_NULL;
    kern_return_t kr = mach_vm_region(mach_task_self(), &next, &size, VM_REGION_BASIC_INFO_64,
                                      (vm_region_info_t)&info, &count, &obj);
    if (obj != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), obj);
    if (kr != KERN_INVALID_ADDRESS && (kr != KERN_SUCCESS || next < base + (1ull << 32)))
        return "guest window still mapped after close";
#endif
    return NULL;
}

static const char *check_integration(const char *path, const NxArm32Pin *pin, unsigned rounds) {
    for (unsigned i = 0; i < rounds; ++i) {
        NxArm32 *a = NULL, *b = NULL;
        CallbackScope first = {pthread_self(), 0xa0000000u + 16*i, 0};
        CallbackScope second = {pthread_self(), 0xb0000000u + 16*i, 0};
        CallbackScope rebound = {pthread_self(), second.tag + 9, 0};
        const char *err = nxhost_arm32_open(path, pin, NX_A32_EXECUTE, &a);
        if (!err) err = nxhost_arm32_open(path, pin, NX_A32_EXECUTE, &b);
        if (!err) err = start_group(a, first.tag);
        if (!err) err = start_group(b, second.tag);
        if (!err) err = check_scope(a, &first);
        if (!err) err = check_scope(b, &second);
        if (!err) {
            // Omitting the callback must trap and drain only this instance.
            const char *trap = worker_call(a, MAIN + 0xa0, 0, 0, 0, 0, 0);
            if (!trap || strcmp(trap, "unhandled ARM32 SVC")) err = "missing isolated SVC trap";
        }
        if (!err) err = close_group(a);
        else nxhost_arm32_close(a);
        if (!err) err = check_scope(b, &rebound);
        if (!err) err = finish_group(b, second.tag);
        if (!err && (first.calls != 2 || second.calls != 2 || rebound.calls != 2))
            err = "callback invoked outside its call";
        if (!err) err = close_group(b);
        else nxhost_arm32_close(b);
        if (err) return err;
    }
    return NULL;
}
