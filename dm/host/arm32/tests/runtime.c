// Only the fixture pinned when the test executable was compiled may be run.
#include "launch.h"
#include "fixture.h"
#include "../../../peanuts/import/nx_crypto.h"
#include <assert.h>
#include <stdio.h>
#include <pthread.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif

enum { MAIN = 0x400000, SDK = 0x420000, ENTRY = MAIN + 64, HLE = 0x0800000c, DATA = 0x18000 };
#include "thread_checks.h"
#include "sync_checks.h"
#include "integration_checks.h"

static uint32_t args[4] = {0, SDK + 65536, HLE, MAIN + DATA};
static NxArm32 *host;
static unsigned calls;
static uint64_t tick, tick_step;
static unsigned tick_reads;

// The two synthetic guests must both be live inside the host at once.
// A serial implementation fails on timeout instead of hanging this test.
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static int rendezvous, arrivals;

uint64_t a32_system_tick(void) {
    if (rendezvous) {
        struct timespec until;
        assert(!clock_gettime(CLOCK_REALTIME, &until));
        until.tv_sec += 5;
        assert(!pthread_mutex_lock(&lock));
        ++arrivals;
        assert(!pthread_cond_broadcast(&changed));
        while (arrivals < 2) assert(!pthread_cond_timedwait(&changed, &lock, &until));
        assert(!pthread_mutex_unlock(&lock));
        return 1;
    }
    ++tick_reads;
    uint64_t sample = tick;
    tick += tick_step;
    return sample;
}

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

static void reject_thread(const char *path, const NxArm32Pin *pin) {
    NxArm32 *h = NULL;
    assert(!nxhost_arm32_open(path, pin, NX_A32_INSPECT, &h));
    nxhost_arm32_close(h);
    const char *err = nxhost_arm32_open(path, pin, NX_A32_EXECUTE, &h);
    assert(err && !strcmp(err, "invalid ARM32 main thread parameters") && !h);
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

static void test_lifecycle(const char *path) {
    open_fixture(path, NX_A32_EXECUTE);
    const uint32_t invalid[][4] = {
        {64, WORKER, TOP, 0xe001}, {0xffff0001u, WORKER, TOP, 0xe201},
        {0x40020, WORKER, TOP, 0xe201}, {40, WORKER + 1, TOP, 0xcc01},
        {40, MAIN + DATA, TOP, 0xcc01}, {40, WORKER, TOP - 1, 0xcc01},
        {40, WORKER, 0x10104000, 0xcc01}, {40, WORKER, 0xffffc000, 0xcc01},
    };
    const uint8_t *out = nxhost_arm32_module(host, 0)->image + DATA + 128;
    for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
        const uint32_t *v = invalid[i];
        assert(!worker_call(host, CREATE, v[0], v[1], OUTPUT, v[2], v[3]));
        assert(!word(out));
    }
    assert(!worker_call(host, START, 0xffff8000u, 0, 0, 0, 0xfa01));
    assert(!worker_call(host, CREATE, 0, WORKER, OUTPUT, TOP, 0) && word(out) == 0x1002);
    assert(!worker_call(host, CREATE, 0, WORKER, OUTPUT, TOP + 0x100000, 0xcc01));
    assert(!word(out));
    for (unsigned i = 1; i <= 8; ++i) {
        assert(!worker_call(host, CREATE, 0x3003f, WORKER, OUTPUT, TOP + i*STEP_BYTES,
                            i == 8 ? 0xce01 : 0));
        assert(word(out) == (i == 8 ? 0 : 0x1002 + i));
    }
    nxhost_arm32_close(host); // eight never-started workers

    open_fixture(path, NX_A32_EXECUTE);
    assert(!check_threads(host, path, &trusted));
    assert(!check_workers(host));
    assert(!check_parent_trap(host));
    nxhost_arm32_close(host);

    const uint32_t bad_entries[] = {RETURN_ONLY, MAIN + 96, MAIN + 0xa0};
    const char *reasons[] = {"ARM32 worker returned without ExitThread",
                             "unsupported ARM32 instruction", "unhandled ARM32 SVC"};
    for (unsigned i = 0; i < 3; ++i) {
        open_fixture(path, NX_A32_EXECUTE);
        assert(!worker_call(host, CREATE, 40, bad_entries[i], OUTPUT, TOP, 0));
        assert(!worker_call(host, CREATE, 40, WORKER, OUTPUT + 64, TOP + STEP_BYTES, 0));
        const char *err = worker_call(host, START_PAIR, 0x1002, 0x1003, 0, 0, 0);
        if (!err) err = wait_one(host, OUTPUT);
        assert(err && !strcmp(err, reasons[i]));
        assert(word(nxhost_arm32_module(host, 0)->image + DATA + 192 + 40) == OUTPUT + 64);
        err = worker_call(host, START, 0x1002, 0, 0, 0, 0);
        assert(err && !strcmp(err, "discard trapped ARM32 instance"));
        nxhost_arm32_close(host);
    }

    open_fixture(path, NX_A32_EXECUTE);
    rendezvous = 1;
    for (unsigned i = 0; i < 2; ++i)
        assert(!worker_call(host, CREATE, 36, MAIN + 0x478, OUTPUT + 64*i, TOP + i*STEP_BYTES, 0));
    assert(!worker_call(host, START_PAIR, 0x1002, 0x1003, 0, 0, 0));
    assert(!wait_one(host, OUTPUT));
    assert(!wait_one(host, OUTPUT + 64));
    assert(arrivals == 2);
    rendezvous = 0;
    assert(!worker_call(host, EXIT_THREAD, 0, 0, 0, 0, 0));
    const char *err = worker_call(host, START, 0, 0, 0, 0, 0);
    assert(err && !strcmp(err, "ARM32 main thread exited"));
    nxhost_arm32_close(host);
    puts("PASS simultaneous workers, bounds, exhaustion, parent and worker traps, main exit");
}

// Reuse one physical slot beyond the table size. Every worker writes
// nonzero TLS and stack cookies. The next one must see clean pages.
static void test_slot_reuse(const char *path) {
    open_fixture(path, NX_A32_EXECUTE);
    const uint8_t *out = nxhost_arm32_module(host, 0)->image + DATA + 128;
    for (unsigned i = 0; i < 24; ++i) {
        uint32_t handle = 0x1002 + i;
        assert(!worker_call(host, CREATE, 32, WORKER, OUTPUT, TOP, 0));
        assert(word(out) == handle);
        if (i) assert(!worker_call(host, START, handle - 1, 0, 0, 0, 0xe401));
        assert(!worker_call(host, START, handle, 0, 0, 0, 0));
        assert(!wait_one(host, OUTPUT));
        assert(word(out + 24) == 0x52 + i && word(out + 40) == OUTPUT);
        assert(!word(out + 12) && !word(out + 16));
        assert(!worker_call(host, CLOSE_HANDLE, handle, 0, 0, 0, 0));
    }
    assert(!worker_call(host, CANCEL, 0xffff8000u, 0, 0, 0, 0));
    assert(!worker_call(host, WAIT, 0, 0, 0, 0, 0xec01));
    assert(!worker_call(host, WAIT, 0, 0, 0, 0, 0xea01));
    nxhost_arm32_close(host);
    puts("PASS 24 worker lifetimes in one slot, fresh stack and TLS, one-shot cancellation");
}

#ifdef NX_A32_SYNC_TEST
static int registered;

void a32_test_wait_registered(uint32_t caller, uint32_t count) {
    if (caller != 0x1003 || count != 1) return;
    assert(!pthread_mutex_lock(&lock));
    registered = 1;
    assert(!pthread_cond_broadcast(&changed));
    assert(!pthread_mutex_unlock(&lock));
}

static void test_close_during_wait(const char *path) {
    open_fixture(path, NX_A32_EXECUTE);
    assert(!worker_call(host, CREATE, 31, WORKER, OUTPUT, TOP, 0));
    assert(!worker_call(host, CREATE, 31, WAIT_PEER, OUTPUT + 64, TOP + STEP_BYTES, 0));
    registered = 0;
    assert(!worker_call(host, START, 0x1003, 0, 0, 0, 0));
    struct timespec until;
    assert(!clock_gettime(CLOCK_REALTIME, &until));
    until.tv_sec += 2;
    assert(!pthread_mutex_lock(&lock));
    while (!registered) assert(!pthread_cond_timedwait(&changed, &lock, &until));
    assert(!pthread_mutex_unlock(&lock));
    // A is dormant but B holds a wait reference. A's stack cannot be recycled yet.
    assert(!worker_call(host, CLOSE_HANDLE, 0x1002, 0, 0, 0, 0));
    assert(!worker_call(host, CREATE, 31, WORKER, OUTPUT + 128, TOP, 0xcc01));
    assert(!worker_call(host, CANCEL, 0x1003, 0, 0, 0, 0));
    assert(!wait_one(host, OUTPUT + 64));
    assert(word(nxhost_arm32_module(host, 0)->image + DATA + 196) == 0xec01);
    assert(!worker_call(host, CREATE, 31, WORKER, OUTPUT + 128, TOP, 0));
    assert(!worker_call(host, START, 0x1002, 0, 0, 0, 0xe401));
    nxhost_arm32_close(host);
    puts("PASS close during registered wait, deferred reclamation and cancelled waiter");
}
#endif

#ifdef __APPLE__
// Check the OS mapping separately from the guest's QueryMemory response.
static void expect_protection(uint32_t guest, vm_prot_t protection) {
    const NxArm32Module *m = nxhost_arm32_module(host, 0);
    mach_vm_address_t address = (uintptr_t)m->image - m->base + guest;
    mach_vm_address_t base = address;
    mach_vm_size_t size = 0;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;
    assert(mach_vm_region(mach_task_self(), &base, &size, VM_REGION_BASIC_INFO_64,
                          (vm_region_info_t)&info, &count, &object) == KERN_SUCCESS);
    if (object != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), object);
    assert(base <= address && address - base < size && info.protection == protection);
}

static void test_host_pages(const char *path) {
    open_fixture(path, NX_A32_EXECUTE);
    const vm_prot_t rw = VM_PROT_READ | VM_PROT_WRITE;
    expect_protection(HEAP, VM_PROT_NONE);
    assert(!worker_call(host, HEAP_SIZE, 0, UNIT, 0, 0, HEAP));
    assert(!worker_call(host, PERMISSION, HEAP, BLOCK_BYTES, 1, 0, 0));
    expect_protection(HEAP, VM_PROT_READ);
    expect_protection(HEAP + BLOCK_BYTES, rw);
    assert(!worker_call(host, PERMISSION, HEAP, BLOCK_BYTES, 3, 0, 0));
    for (uint32_t i = 0; i < 65; ++i) {
        uint32_t offset = i * BLOCK_BYTES;
        assert(!worker_call(host, MOVE, DEST + offset, HEAP + offset, BLOCK_BYTES,
                            0, i == 64 ? 0xce01 : 0));
        expect_protection(HEAP + offset, i == 64 ? rw : VM_PROT_NONE);
        expect_protection(DEST + offset, i == 64 ? VM_PROT_NONE : rw);
    }
    for (uint32_t i = 0; i < 64; ++i) {
        uint32_t offset = i * BLOCK_BYTES;
        assert(!worker_call(host, UNMOVE, DEST + offset, HEAP + offset, BLOCK_BYTES, 0, 0));
        expect_protection(HEAP + offset, rw);
        expect_protection(DEST + offset, VM_PROT_NONE);
    }
    assert(!worker_call(host, HEAP_SIZE, 0, 0, 0, 0, HEAP));
    expect_protection(HEAP, VM_PROT_NONE);
    nxhost_arm32_close(host);
    puts("PASS host page protections, 64 moves, non-destructive exhaustion and unmap");
}
#endif

int main(void) {
    alarm(30);
#ifdef __APPLE__
    test_host_pages("code/arm32.pack");
#endif
#ifdef NX_A32_SYNC_TEST
    test_close_during_wait("code/arm32.pack");
#endif
    const char *path = "code/arm32.pack";
#ifdef NX_ARM32_LAUNCH_FIXTURE
    char *argv[] = {"nxhost", "--arm32-fixture", "code", NULL};
    assert(a32_launch_fixture(2, argv) == 2);
    assert(a32_launch_fixture(4, argv) == 2);
    argv[1] = "--unknown";
    assert(a32_launch_fixture(3, argv) == 2);
    argv[1] = "--arm32-fixture";
    argv[2] = "compact";
    assert(a32_launch_fixture(3, argv) == 1);
    argv[2] = "code";
    NxArm32 *candidate = NULL;
    assert(a32_open_package("code", NULL, &candidate) && !candidate);
    assert(!symlink("code", "alias"));
    assert(a32_open_package("alias", &trusted, &candidate) && !candidate);
    assert(!unlink("alias"));
    assert(!symlink("absent", "code/pack.tsv"));
    assert(a32_open_package("code", &trusted, &candidate) && !candidate);
    assert(!unlink("code/pack.tsv"));
    FILE *manifest = fopen("code/pack.tsv", "wb");
    assert(manifest && !fclose(manifest));
    assert(a32_open_package("code", &trusted, &candidate) && !candidate);
    assert(!unlink("code/pack.tsv"));
    // Simulate a file replacement between Java preflight and native open.
    assert(!rename(path, "code/original"));
    assert(!symlink("original", path));
    assert(a32_open_package("code", &trusted, &candidate) && !candidate);
    assert(!unlink(path));
    assert(!rename("compact/arm32.pack", path));
    const char *swapped = a32_open_package("code", &trusted, &candidate);
    assert(swapped && !strcmp(swapped, "untrusted ARM32 package") && !candidate);
    assert(!rename(path, "compact/arm32.pack"));
    assert(!rename("code/original", path));
    puts("PASS package directory, mixed manifest, symlinks and swapped cache refusal");
    assert(!a32_launch_fixture(3, argv));
    open_fixture(path, NX_A32_INSPECT);
    assert(a32_run_main(host));
    nxhost_arm32_close(host);
    open_fixture(path, NX_A32_EXECUTE);
    assert(!a32_run_main(host));
    assert(!strcmp(a32_run_main(host), "ARM32 main thread exited"));
    nxhost_arm32_close(host);
    puts("PASS pinned process entry, bad arguments, wrong pin, worker, exit and reentry guard");
#endif
    uint32_t result = 0;
    open_fixture(path, NX_A32_EXECUTE);
    const char *mem_err = check_memory(host);
    if (mem_err) fprintf(stderr, "%s\n", mem_err);
    assert(!mem_err);
    nxhost_arm32_close(host);
    printf("PASS heap, permissions, spans, mapped worker stack and copy-back on %ld-byte pages\n",
           sysconf(_SC_PAGESIZE));
    const char *integration_err = check_integration(path, &trusted, 5);
    if (integration_err) fprintf(stderr, "%s\n", integration_err);
    assert(!integration_err);
    puts("PASS integration: 5 paired rounds, 80 workers, isolated callbacks and teardown");
    test_lifecycle(path);
    test_slot_reuse(path);
    open_fixture(path, NX_A32_EXECUTE);
    const char *sync_err = check_sync(host);
    if (sync_err) fprintf(stderr, "%s\n", sync_err);
    assert(!sync_err);
    uint64_t begin = test_ns();
    nxhost_arm32_close(host);
    assert(test_ns() - begin < 2000000000);
    puts("PASS persistent workers, wait-any, timeout, cancellation, stale handles, sleep and shutdown");
    reject_thread("bad_priority/arm32.pack", &bad_priority);
    reject_thread("bad_core/arm32.pack", &bad_core);
    puts("PASS invalid priority and core rejected for execution, inspect remains available");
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
    const char *thread_err = check_threads(host, path, &trusted);
    if (thread_err) fprintf(stderr, "%s\n", thread_err);
    assert(!thread_err);
    puts("PASS 16 thread queries, register outputs, handle errors and separate TLS and stacks");
    thread_err = check_workers(host);
    if (thread_err) fprintf(stderr, "%s\n", thread_err);
    assert(!thread_err);
    puts("PASS worker pair, creation, deferred start, guest IDs, stacks, TLS, exit and completion waits");
    const uint64_t samples[] = {0, 0xffffffffull, 0x100000000ull, 0xfedcba9876543210ull, UINT64_MAX};
    uint32_t clock_args[4] = {1, 2, MAIN + DATA + 96, 0x89abcdefu};
    for (unsigned i = 0; i < sizeof samples / sizeof *samples; ++i) {
        tick = samples[i];
        assert(!nxhost_arm32_call(host, MAIN + 0x80, clock_args, i ? NULL : service, &calls, &result));
        assert(result == (uint32_t)tick && word(m->image + DATA + 96) == result);
        assert(word(m->image + DATA + 100) == (uint32_t)(tick >> 32));
        assert(word(m->image + DATA + 104) == clock_args[3] && tick_reads == i + 1);
    }
    // Each triplet must consume exactly three samples, even at rollover.
    const uint64_t starts[] = {0, 0xfffffffeull, 0xffffffffull, 0xdead0000beef1234ull, UINT64_MAX};
    clock_args[0] = 0x11223344;
    clock_args[1] = 0x55667788;
    for (unsigned i = 0; i < sizeof starts / sizeof *starts; ++i) {
        tick = starts[i];
        tick_step = (i == 0 || tick == UINT64_MAX) ? 0 : 1;
        unsigned prior = tick_reads;
        assert(!nxhost_arm32_call(host, MAIN + 0x100, clock_args, NULL, NULL, &result));
        assert(tick_reads == prior + 3 && result == (uint32_t)(starts[i] + tick_step));
        const uint8_t *saved = m->image + DATA + 96;
        for (unsigned j = 0; j < 3; ++j) {
            uint64_t expected = starts[i] + j * tick_step;
            assert(word(saved + 8 * j) == (uint32_t)expected);
            assert(word(saved + 8 * j + 4) == (uint32_t)(expected >> 32));
        }
        assert(word(saved + 24) == clock_args[3]);
    }
    puts("PASS CNTPCT / SVC / CNTVCT, frozen clock, rollover, live registers and predicates");
    unsigned prior = tick_reads;
    const char *unsupported = nxhost_arm32_call(host, MAIN + 0xa0, clock_args, NULL, NULL, &result);
    assert(unsupported && !strcmp(unsupported, "unhandled ARM32 SVC") && tick_reads == prior);
    puts("PASS GetSystemTick register pairs, rollover, preserved r2/r3 and exact SVC ID");
    puts("PASS 8/8 ARM32 pack dispatch, second directory slot, stack, TLS, writable data, SVC and HLE");
    nxhost_arm32_close(host);
    open_fixture(path, NX_A32_EXECUTE);
    unsupported = nxhost_arm32_call(host, MAIN + 0x200, clock_args, NULL, NULL, &result);
    assert(unsupported && !strcmp(unsupported, "unsupported ARM32 instruction") && tick_reads == prior);
    nxhost_arm32_close(host);
    const uint32_t unsupported_calls[] = {0x380, 0x3a0, 0x670};
    for (unsigned i = 0; i < sizeof unsupported_calls / sizeof *unsupported_calls; ++i) {
        open_fixture(path, NX_A32_EXECUTE);
        assert(!check_cookies(host, 0, 1));
        unsupported = nxhost_arm32_call(host, MAIN + unsupported_calls[i], args, NULL, NULL, &result);
        assert(unsupported && !strcmp(unsupported, "unhandled ARM32 SVC"));
        nxhost_arm32_close(host);
    }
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
