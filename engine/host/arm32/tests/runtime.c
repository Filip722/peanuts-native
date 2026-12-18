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
#include <sys/stat.h>
#ifdef __APPLE__
#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif

enum { MAIN = 0x400000, SDK = 0x420000, ENTRY = MAIN + 64, HLE = 0x0800000c, DATA = 0x18000 };
#include "thread_checks.h"
#include "sync_checks.h"
#include "integration_checks.h"
#include "calls_checks.h"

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

static unsigned entropy_reads;
uint64_t a32_entropy64(void) {
    return UINT64_C(0xfedcba9800000000) | ++entropy_reads;
}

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
// A registration barrier makes wake order independent of pthread scheduling.
enum {
    ARB_LOCK = MAIN + 0x900, ARB_UNLOCK = MAIN + 0x910,
    CV_WAIT = MAIN + 0x920, CV_SIGNAL = MAIN + 0x930,
    CV_WORKER = MAIN + 0x940, LOCK_WORKER = MAIN + 0x960, CV_FOREVER = MAIN + 0x9a0,
    MUTEX = OUTPUT + 384, KEY = MUTEX + 4, OTHER = MUTEX + 8, CONTENDED = 0x40000000
};
static uint32_t parked;

void a32_test_lock_registered(uint32_t handle) {
    assert(!pthread_mutex_lock(&lock));
    parked = handle;
    assert(!pthread_cond_broadcast(&changed));
    assert(!pthread_mutex_unlock(&lock));
}

static void store_word(uint32_t addr, uint32_t value) {
    assert(!worker_call(host, STORE, addr, value, 0, 0, value));
}

static void expect_word(uint32_t addr, uint32_t value) {
    assert(!worker_call(host, LOAD, addr, 0, 0, 0, value));
}

enum { PORT = MAIN + 0xb00, SEND = PORT + 16, NAME = MAIN + DATA + 480 };

static uint32_t port_call(uint32_t addr, uint32_t expected) {
    assert(!worker_call(host, PORT, 0xaaaa, addr, NAME + 16, 0xcafe, expected));
    const uint8_t *out = nxhost_arm32_module(host, 0)->image + DATA + 496;
    assert(word(out + 4) == 0xcafe);
    assert(expected ? !word(out) : word(out) > 0x30000000);
    return word(out);
}

static int unsupported_sm(void *user, NxArm32Event event, uint32_t id, uint32_t pc, uint32_t r[4]) {
    assert(event == NX_A32_SVC && id == 0x21 && pc == SEND);
    assert(!memcmp(user, r, 4 * sizeof *r));
    r[0] = 0x1234;
    return 1;
}

static void check_rejected(uint32_t tls, uint32_t handle, const uint32_t packet[16]) {
    for (unsigned i = 0; i < 16; ++i) store_word(tls + i * 4, packet[i]);
    uint32_t in[] = {handle, 1, 2, 3}, result;
    assert(!nxhost_arm32_call(host, SEND, in, unsupported_sm, in, &result));
    assert(result == 0x1234);
    for (unsigned i = 0; i < 16; ++i) expect_word(tls + i * 4, packet[i]);
}

static void lm_send(uint32_t tls, uint32_t handle, const uint32_t req[16], uint32_t status) {
    for (unsigned i = 0; i < 16; ++i) store_word(tls + i * 4, req[i]);
    assert(!worker_call(host, SEND, handle, 0, 0, 0, status));
    if (status) for (unsigned i = 0; i < 16; ++i) expect_word(tls + i * 4, req[i]);
}

static uint32_t lm_move(uint32_t tls, uint32_t parent, const uint32_t req[16]) {
    lm_send(tls, parent, req, 0);
    const uint32_t expected[] = {0, 0x80000008, 32, 0, 0x4f434653, 0, 0, 0, 0, 0, 0, 0};
    for (unsigned i = 0; i < 12; ++i)
        if (i != 3) expect_word(tls + i * 4, expected[i]);
    expect_word(tls + 48, req[12]);
    uint32_t in[] = {tls + 12, 0, 0, 0}, child;
    assert(!nxhost_arm32_call(host, LOAD, in, NULL, NULL, &child));
    assert(child && child != parent);
    return child;
}

static void test_lm(const char *path) {
    open_fixture(path, NX_A32_EXECUTE);
    uint32_t tls;
    assert(!nxhost_arm32_call(host, PORT + 32, args, NULL, NULL, &tls));
    store_word(NAME, 0x003a6d73);
    uint32_t sm = port_call(NAME, 0);
    const uint32_t pid[16] = {4, 0x8000000a, 1, 0, 0, 0, 0, 0, 0x49434653};
    uint32_t get[16] = {4, 10, 0, 0, 0x49434653, 0, 1, 0, 0x6d6c, 0, 0, 0, 0x1234};
    check_rejected(tls, sm, get);
    lm_send(tls, sm, pid, 0);
    get[9] = 1;
    check_rejected(tls, sm, get);
    get[9] = 0;
    uint32_t lm = lm_move(tls, sm, get);
    check_rejected(tls, lm, get);
    assert(!worker_call(host, CLOSE_HANDLE, sm, 0, 0, 0, 0));
    lm_send(tls, sm, get, 0xe401);
    uint32_t logger = lm_move(tls, lm, pid);
    assert(logger != sm);
    check_rejected(tls, logger, pid);
    assert(!worker_call(host, CLOSE_HANDLE, lm, 0, 0, 0, 0));
    lm_send(tls, lm, pid, 0xe401);
    const uint32_t query[16] = {5, 8, 0, 0, 0x49434653, 0, 3};
    lm_send(tls, logger, query, 0);
    assert(!worker_call(host, CLOSE_HANDLE, logger, 0, 0, 0, 0));
    lm_send(tls, logger, query, 0xe401);
    sm = port_call(NAME, 0);
    lm_send(tls, sm, pid, 0);
    for (int i = 0; i < 7; ++i) lm_move(tls, sm, get);
    lm_send(tls, sm, get, 0xce01);
    nxhost_arm32_close(host);
    puts("PASS lm acquisition, OpenLogger, reply bounds, session isolation, stale handles and exhaustion");
}

static void test_fsp(const char *path) {
    open_fixture(path, NX_A32_EXECUTE);
    uint32_t tls;
    assert(!nxhost_arm32_call(host, PORT + 32, args, NULL, NULL, &tls));
    store_word(NAME, 0x003a6d73);
    uint32_t sm = port_call(NAME, 0);
    uint32_t pid[16] = {4, 0x8000000a, 1, 0, 0, 0, 0, 0, 0x49434653};
    uint32_t get[16] = {4, 10, 0, 0, 0x49434653, 0, 1, 0, 0x2d707366, 0x00767273};
    check_rejected(tls, sm, get);
    lm_send(tls, sm, pid, 0);
    get[9] |= 0x01000000;
    check_rejected(tls, sm, get);
    get[9] &= 0x00ffffff;
    uint32_t fs = lm_move(tls, sm, get);
    uint32_t other = lm_move(tls, sm, get);
    const uint32_t convert[16] = {5, 8, 0, 0, 0x49434653};
    const uint32_t clone[16] = {5, 8, 0, 0, 0x49434653, 0, 2};
    const uint32_t tagged[16] = {5, 9, 0, 0, 0x49434653, 0, 4, 0, 123};
    const uint32_t mode[16] = {4, 8, 0, 0, 0x49434653, 0, 1005};
    uint32_t domain[16] = {4, 12, 0, 0, 0x00100001, 1, 0, 0, 0x49434653, 0, 1005};
    uint32_t init[16] = {4, 0x8000000e, 1, 7, 0, 0, 0, 0, 0x00180001, 1, 0, 0,
                         0x49434653, 0, 1};
    store_word(tls + 64, 0);
    store_word(tls + 68, 0);
    store_word(tls + 72, 0xabc);
    check_rejected(tls, sm, convert);
    lm_send(tls, fs, convert, 0);
    expect_word(tls + 4, 9);
    expect_word(tls + 32, 1);
    check_rejected(tls, fs, convert);
    check_rejected(tls, fs, domain);
    check_rejected(tls, fs, mode);
    check_rejected(tls, other, init);
    init[9] = 2;
    check_rejected(tls, fs, init);
    init[9] = 1;
    init[8] = 0x00140001;
    check_rejected(tls, fs, init);
    init[8] = 0x00180001;
    init[2] = 3;
    check_rejected(tls, fs, init);
    init[2] = 1;
    lm_send(tls, fs, init, 0);
    expect_word(tls + 4, 12);
    expect_word(tls + 32, 0x4f434653);
    expect_word(tls + 72, 0xabc);
    check_rejected(tls, fs, init);
    uint32_t child = lm_move(tls, fs, clone);
    uint32_t copy = lm_move(tls, child, tagged);
    assert(!worker_call(host, CLOSE_HANDLE, fs, 0, 0, 0, 0));
    lm_send(tls, fs, domain, 0xe401);
    domain[15] = 0x5678;
    lm_send(tls, child, domain, 0);
    for (unsigned i = 0; i < 16; ++i)
        expect_word(tls + 4*i, i == 1 ? 13 : i == 8 ? 0x4f434653 : i == 15 ? 0x5678 : 0);
    domain[10] = 200; // No mounted RomFS. Never report a fabricated storage object.
    check_rejected(tls, copy, domain);
    domain[10] = 1005;
    check_rejected(tls, other, mode);
    pid[10] = 1;
    lm_send(tls, other, pid, 0);
    lm_send(tls, other, mode, 0);
    expect_word(tls + 4, 9);
    expect_word(tls + 32, 0);
    const uint32_t release[16] = {4, 8, 0, 0, 2, 1};
    lm_send(tls, copy, release, 0);
    check_rejected(tls, child, domain);
    check_rejected(tls, copy, clone);
    for (unsigned i = 0; i < 2; ++i)
        assert(!worker_call(host, CLOSE_HANDLE, i ? copy : child, 0, 0, 0, 0));
    for (unsigned i = 0; i < 12; ++i) {
        fs = lm_move(tls, sm, get);
        check_rejected(tls, fs, mode);
        assert(!worker_call(host, CLOSE_HANDLE, fs, 0, 0, 0, 0));
    }
    lm_send(tls, other, mode, 0);
    for (int i = 0; i < 6; ++i) lm_move(tls, other, clone);
    lm_send(tls, other, clone, 0xce01);
    nxhost_arm32_close(host);
    puts("PASS fsp-srv, domain and plain PID, clones, isolation, close, exhaustion and rejected storage");
}

static void storage_request(uint32_t tls, uint32_t fs, const uint32_t packet[20], int reject) {
    for (unsigned i = 16; i < 20; ++i) store_word(tls + i*4, packet[i]);
    if (reject) check_rejected(tls, fs, packet);
    else {
        lm_send(tls, fs, packet, 0);
        expect_word(tls + 4, 12);
        expect_word(tls + 32, 0x4f434653);
        expect_word(tls + 40, 0);
    }
    for (unsigned i = 16; i < 20; ++i) expect_word(tls + i*4, packet[i]);
}

static void test_storage(void) {
    // A sparse synthetic image spans 4 GiB without allocating it.
    const char *file = "romfs/arm32.romfs";
    assert(!symlink("code", "romfs"));
    assert(a32_open_prepared("code", &trusted, &host) && !host);
    assert(!unlink("romfs") && !mkdir("romfs", 0700));
    const uint64_t size = UINT64_C(0x100000104), header = 80;
    uint8_t prefix[96] = "PNROMFS1";
    memcpy(prefix + 8, &trusted.title, 8);
    memcpy(prefix + 16, &trusted.version, 4);
    memcpy(prefix + 20, trusted.revision, 32);
    memcpy(prefix + 52, trusted.digest, 32);
    memcpy(prefix + 88, &size, 8);
    FILE *fp = fopen(file, "wbx");
    assert(fp && fwrite(prefix, 1, sizeof prefix, fp) == sizeof prefix);
    assert(fwrite(&header, 8, 1, fp) == 1 && !fflush(fp));
    assert(a32_open_prepared("code", &trusted, &host) && !host);
    assert(!fseeko(fp, (off_t)(96 + size - 4), SEEK_SET));
    uint32_t last = 0x78563412;
    assert(fwrite(&last, 4, 1, fp) == 1 && !fflush(fp));
    prefix[52] ^= 1;
    rewind(fp);
    assert(fwrite(prefix, 1, sizeof prefix, fp) == sizeof prefix && !fflush(fp));
    assert(a32_open_prepared("code", &trusted, &host) && !host);
    prefix[52] ^= 1;
    rewind(fp);
    assert(fwrite(prefix, 1, sizeof prefix, fp) == sizeof prefix && !fclose(fp));
    assert(!a32_open_prepared("code", &trusted, &host));
    uint32_t tls;
    assert(!nxhost_arm32_call(host, PORT + 32, args, NULL, NULL, &tls));
    store_word(NAME, 0x003a6d73);
    uint32_t sm = port_call(NAME, 0);
    const uint32_t pid[16] = {4, 0x8000000a, 1, 0, 0, 0, 0, 0, 0x49434653};
    const uint32_t get[16] = {4, 10, 0, 0, 0x49434653, 0, 1, 0, 0x2d707366, 0x00767273};
    lm_send(tls, sm, pid, 0);
    uint32_t fs = lm_move(tls, sm, get);
    const uint32_t convert[16] = {5, 8, 0, 0, 0x49434653};
    const uint32_t init[16] = {4, 0x8000000e, 1, 0, 0, 0, 0, 0, 0x00180001, 1, 0, 0, 0x49434653, 0, 1};
    const uint32_t open[16] = {4, 12, 0, 0, 0x00100001, 1, 0, 0, 0x49434653, 0, 200};
    lm_send(tls, fs, convert, 0);
    check_rejected(tls, fs, open);
    lm_send(tls, fs, init, 0);
    lm_send(tls, fs, open, 0);
    expect_word(tls + 4, 13);
    expect_word(tls + 16, 1);
    expect_word(tls + 32, 0x4f434653);
    expect_word(tls + 48, 2);
    const uint32_t clone[16] = {5, 8, 0, 0, 0x49434653, 0, 2};
    uint32_t child = lm_move(tls, fs, clone);
    uint32_t query[16] = {4, 12, 0, 0, 0x00100001, 2, 0, 0, 0x49434653, 0, 4};
    lm_send(tls, child, query, 0);
    expect_word(tls + 4, 14);
    expect_word(tls + 48, (uint32_t)size);
    expect_word(tls + 52, 1);
    const uint32_t dst = NAME + 48;
    uint32_t packet[20] = {0x01000004, 16, 4, dst, 1, 0, 0, 0, 0x00200001, 2, 0, 0,
                           0x49434653, 0, 0, 0, 0x100, 1, 4, 0};
    store_word(dst + 4, 0x5555);
    storage_request(tls, child, packet, 0);
    expect_word(dst, last);
    expect_word(dst + 4, 0x5555);
    // Receive buffer larger than requested read (and NonDevice flag 3) must succeed without overrunning.
    packet[2] = 8;
    packet[4] = 3;
    store_word(dst, 0);
    storage_request(tls, child, packet, 0);
    expect_word(dst, last);
    expect_word(dst + 4, 0x5555);
    packet[2] = 4;
    packet[4] = 1;
    const uint32_t bad[][2] = {{0, 0x00100004}, {1, 15}, {2, 3}, {3, MAIN}, {3, UINT32_MAX-1},
        {3, tls}, {4, 2}, {4, 0x10000000}, {4, 0x01000000}, {9, 1}, {9, 3},
        {14, 1}, {16, 0x101}, {17, UINT32_MAX}, {19, 1}};
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) {
        uint32_t field = bad[i][0], saved = packet[field];
        packet[field] = bad[i][1];
        storage_request(tls, fs, packet, 1);
        packet[field] = saved;
        expect_word(dst, last);
    }
    packet[16] = packet[17] = packet[4] = 0;
    storage_request(tls, fs, packet, 0);
    expect_word(dst, 80);
    assert(!truncate(file, 96 + 2));
    storage_request(tls, fs, packet, 1);
    expect_word(dst, 80);
    const uint32_t release[16] = {4, 8, 0, 0, 2, 2};
    lm_send(tls, fs, release, 0);
    check_rejected(tls, child, query);
    lm_send(tls, fs, open, 0);
    expect_word(tls + 48, 3);
    check_rejected(tls, fs, query);
    nxhost_arm32_close(host);
    assert(!unlink(file) && !rmdir("romfs"));
    puts("PASS read-only RomFS, pinned slot, domain IDs, clones, >4 GiB, bounds, short reads and close");
}

static void write_guest_bytes(uint32_t addr, const void *src, size_t n) {
    const uint8_t *p = src;
    uint32_t i = 0;
    while (i + 4 <= n) {
        uint32_t w;
        memcpy(&w, p + i, 4);
        store_word(addr + i, w);
        i += 4;
    }
    if (i < n) {
        uint32_t w = 0;
        memcpy(&w, p + i, n - i);
        store_word(addr + i, w);
    }
}

static void fs_send_words(uint32_t tls, uint32_t handle, const uint32_t *msg, unsigned nwords) {
    for (unsigned i = 0; i < nwords; ++i) store_word(tls + 4 * i, msg[i]);
    assert(!worker_call(host, SEND, handle, 0, 0, 0, 0));
}

static void test_save_fs(const char *path) {
    char savedir[256];
    assert(getcwd(savedir, sizeof savedir));
    assert(strlen(savedir) + 16 < sizeof savedir);
    strcat(savedir, "/save_test");
    assert(!setenv("DM_SAVE", savedir, 1));
    open_fixture(path, NX_A32_EXECUTE);
    uint32_t tls;
    assert(!nxhost_arm32_call(host, PORT + 32, args, NULL, NULL, &tls));
    store_word(NAME, 0x003a6d73);
    uint32_t sm = port_call(NAME, 0);
    const uint32_t pid[16] = {4, 0x8000000a, 1, 0, 0, 0, 0, 0, 0x49434653};
    const uint32_t get[16] = {4, 10, 0, 0, 0x49434653, 0, 1, 0, 0x2d707366, 0x00767273};
    lm_send(tls, sm, pid, 0);
    uint32_t fs = lm_move(tls, sm, get);
    const uint32_t convert[16] = {5, 8, 0, 0, 0x49434653};
    const uint32_t init[16] = {4, 0x8000000e, 1, 0, 0, 0, 0, 0, 0x00180001, 1, 0, 0, 0x49434653, 0, 1};
    lm_send(tls, fs, convert, 0);
    lm_send(tls, fs, init, 0);

    // QueryPointerBufferSize on fsp-srv returns 0xC00.
    const uint32_t qpb[16] = {5, 8, 0, 0, 0x49434653, 0, 3};
    lm_send(tls, fs, qpb, 0);
    expect_word(tls + 32, 0xc00);

    // fsp-srv cmd 51 (OpenSaveDataFileSystem): 72B payload (space_id + 64B attr, type=1).
    uint32_t open_save[36] = {0};
    open_save[0] = 4;
    open_save[1] = 30; // 8 pre+dom+post + 4 SFCI + 18 payload
    open_save[4] = ((16 + 72) << 16) | 1;
    open_save[5] = 1; // root domain object
    open_save[8] = 0x49434653;
    open_save[10] = 51;
    open_save[12] = 1; // space_id = User
    open_save[22] = 1; // save_data_type = Account (+0x28)
    fs_send_words(tls, fs, open_save, 36);
    expect_word(tls + 32, 0x4f434653);
    expect_word(tls + 40, 0);
    uint32_t fsid = 0;
    assert(!nxhost_arm32_call(host, LOAD, (const uint32_t[4]){tls + 48}, NULL, NULL, &fsid));
    assert(fsid == 2);

    assert(!worker_call(host, HEAP_SIZE, 0, UNIT, 0, 0, HEAP));
    const uint32_t pbuf1 = HEAP, pbuf2 = HEAP + 0x400, iobuf = HEAP + 0x800;
    uint8_t p1[0x304] = {0}, p2[0x304] = {0};

    // GetEntryType on missing file -> ResultPathNotFound (0x202).
    strcpy((char *)p1, "/sub/save.dat");
    write_guest_bytes(pbuf1, p1, sizeof p1);
    uint32_t req[24] = {0};
    req[0] = 0x00010004; // 1 X descriptor
    req[1] = 12;
    req[2] = (0x301u << 16);
    req[3] = pbuf1;
    req[4] = (16u << 16) | 1;
    req[5] = fsid;
    req[8] = 0x49434653;
    req[10] = 7; // GetEntryType
    fs_send_words(tls, fs, req, 16);
    expect_word(tls + 40, 0x202);

    // Path traversal rejection -> ResultInvalidPath (0x2EE602).
    strcpy((char *)p1, "/../escape");
    write_guest_bytes(pbuf1, p1, sizeof p1);
    fs_send_words(tls, fs, req, 16);
    expect_word(tls + 40, 0x2ee602);

    // CreateDirectory("/sub").
    strcpy((char *)p1, "/sub");
    write_guest_bytes(pbuf1, p1, sizeof p1);
    req[10] = 2; // CreateDirectory
    fs_send_words(tls, fs, req, 16);
    expect_word(tls + 40, 0);

    // CreateFile("/sub/save.dat", mode=0, size=16).
    strcpy((char *)p1, "/sub/save.dat");
    write_guest_bytes(pbuf1, p1, sizeof p1);
    memset(req, 0, sizeof req);
    req[0] = 0x00010004;
    req[1] = 16; // 8 + 4 SFCI + 4 payload (16B)
    req[2] = (0x301u << 16);
    req[3] = pbuf1;
    req[4] = (32u << 16) | 1;
    req[5] = fsid;
    req[8] = 0x49434653;
    req[10] = 0; // CreateFile
    req[14] = 16; // size = 16
    fs_send_words(tls, fs, req, 20);
    expect_word(tls + 40, 0);

    // OpenFile("/sub/save.dat", mode=3).
    memset(req, 0, sizeof req);
    req[0] = 0x00010004;
    req[1] = 13; // 8 + 4 SFCI + 1 payload (4B)
    req[2] = (0x301u << 16);
    req[3] = pbuf1;
    req[4] = (20u << 16) | 1;
    req[5] = fsid;
    req[8] = 0x49434653;
    req[10] = 8; // OpenFile
    req[12] = 3; // R|W
    fs_send_words(tls, fs, req, 18);
    expect_word(tls + 40, 0);
    uint32_t fid = 0;
    assert(!nxhost_arm32_call(host, LOAD, (const uint32_t[4]){tls + 48}, NULL, NULL, &fid));
    assert(fid == 3);

    // IFile::Write(opt=1, off=4, size=8) with A descriptor.
    store_word(iobuf, 0xdeadbeef);
    store_word(iobuf + 4, 0xcafebabe);
    memset(req, 0, sizeof req);
    req[0] = 0x00100004; // 1 A descriptor
    req[1] = 18; // 8 + 4 SFCI + 6 payload (24B)
    req[2] = 8; req[3] = iobuf; req[4] = 1; // A[0]
    req[8] = (40u << 16) | 1;
    req[9] = fid;
    req[12] = 0x49434653;
    req[14] = 1; // Write
    req[16] = 1; // opt = Flush
    req[18] = 4; // off = 4
    req[20] = 8; // size = 8
    fs_send_words(tls, fs, req, 24);
    expect_word(tls + 40, 0);

    // IFile::Read(opt=0, off=4, size=8) with B descriptor.
    store_word(iobuf + 16, 0);
    store_word(iobuf + 20, 0);
    memset(req, 0, sizeof req);
    req[0] = 0x01000004; // 1 B descriptor
    req[1] = 18;
    req[2] = 8; req[3] = iobuf + 16; req[4] = 1; // B[0]
    req[8] = (40u << 16) | 1;
    req[9] = fid;
    req[12] = 0x49434653;
    req[14] = 0; // Read
    req[18] = 4; // off = 4
    req[20] = 8; // size = 8
    fs_send_words(tls, fs, req, 24);
    expect_word(tls + 40, 0);
    expect_word(tls + 48, 8);
    expect_word(iobuf + 16, 0xdeadbeef);
    expect_word(iobuf + 20, 0xcafebabe);

    // IFile::SetSize(12) and GetSize() == 12.
    memset(req, 0, sizeof req);
    req[0] = 4; req[1] = 14;
    req[4] = (24u << 16) | 1; req[5] = fid;
    req[8] = 0x49434653; req[10] = 3; // SetSize
    req[12] = 12;
    fs_send_words(tls, fs, req, 16);
    expect_word(tls + 40, 0);
    memset(req, 0, sizeof req);
    req[0] = 4; req[1] = 12;
    req[4] = (16u << 16) | 1; req[5] = fid;
    req[8] = 0x49434653; req[10] = 4; // GetSize
    fs_send_words(tls, fs, req, 14);
    expect_word(tls + 40, 0);
    expect_word(tls + 48, 12);

    // Close IFile domain object.
    const uint32_t close_f[16] = {4, 8, 0, 0, 2, fid};
    lm_send(tls, fs, close_f, 0);

    // OpenDirectory("/sub", mode=3) -> GetEntryCount == 1 -> Read 1 entry.
    strcpy((char *)p1, "/sub");
    write_guest_bytes(pbuf1, p1, sizeof p1);
    memset(req, 0, sizeof req);
    req[0] = 0x00010004; req[1] = 13;
    req[2] = (0x301u << 16); req[3] = pbuf1;
    req[4] = (20u << 16) | 1; req[5] = fsid;
    req[8] = 0x49434653; req[10] = 9; req[12] = 3;
    fs_send_words(tls, fs, req, 18);
    expect_word(tls + 40, 0);
    uint32_t did = 0;
    assert(!nxhost_arm32_call(host, LOAD, (const uint32_t[4]){tls + 48}, NULL, NULL, &did));
    assert(did == 4);

    memset(req, 0, sizeof req);
    req[0] = 4; req[1] = 12;
    req[4] = (16u << 16) | 1; req[5] = did;
    req[8] = 0x49434653; req[10] = 1; // GetEntryCount
    fs_send_words(tls, fs, req, 14);
    expect_word(tls + 40, 0);
    expect_word(tls + 48, 1);

    memset(req, 0, sizeof req);
    req[0] = 0x01000004; req[1] = 12;
    req[2] = 0x310; req[3] = iobuf; req[4] = 1;
    req[8] = (16u << 16) | 1; req[9] = did;
    req[12] = 0x49434653; req[14] = 0; // Read
    fs_send_words(tls, fs, req, 18);
    expect_word(tls + 40, 0);
    expect_word(tls + 48, 1);
    expect_word(iobuf + 0x304, 1); // type = File
    expect_word(iobuf + 0x308, 12); // size = 12
    const uint32_t close_d[16] = {4, 8, 0, 0, 2, did};
    lm_send(tls, fs, close_d, 0);

    // RenameFile("/sub/save.dat", "/sub/renamed.dat") + Commit + DeleteDirectoryRecursively("/sub").
    strcpy((char *)p1, "/sub/save.dat");
    strcpy((char *)p2, "/sub/renamed.dat");
    write_guest_bytes(pbuf1, p1, sizeof p1);
    write_guest_bytes(pbuf2, p2, sizeof p2);
    memset(req, 0, sizeof req);
    req[0] = 0x00020004; req[1] = 12; // 2 X descriptors (off=24, cm=32 -> req[8])
    req[2] = (0x301u << 16); req[3] = pbuf1;
    req[4] = (0x301u << 16); req[5] = pbuf2;
    req[8] = (16u << 16) | 1; req[9] = fsid;
    req[12] = 0x49434653; req[14] = 5; // RenameFile
    fs_send_words(tls, fs, req, 18);
    expect_word(tls + 40, 0);

    memset(req, 0, sizeof req);
    req[0] = 4; req[1] = 12;
    req[4] = (16u << 16) | 1; req[5] = fsid;
    req[8] = 0x49434653; req[10] = 10; // Commit
    fs_send_words(tls, fs, req, 14);
    expect_word(tls + 40, 0);

    strcpy((char *)p1, "/sub");
    write_guest_bytes(pbuf1, p1, sizeof p1);
    memset(req, 0, sizeof req);
    req[0] = 0x00010004; req[1] = 12;
    req[2] = (0x301u << 16); req[3] = pbuf1;
    req[4] = (16u << 16) | 1; req[5] = fsid;
    req[8] = 0x49434653; req[10] = 4; // DeleteDirectoryRecursively
    fs_send_words(tls, fs, req, 16);
    expect_word(tls + 40, 0);

    nxhost_arm32_close(host);
    assert(!rmdir(savedir));
    assert(!unsetenv("DM_SAVE"));
    puts("PASS fsp-srv save data IPC (IFileSystem, IFile, IDirectory, Rename, Commit, traversal guard)");
}

static void test_sm(const char *path) {
    open_fixture(path, NX_A32_EXECUTE);
    uint32_t tls;
    assert(!nxhost_arm32_call(host, PORT + 32, args, NULL, NULL, &tls));
    port_call(0, 0xe601);
    port_call(UINT32_MAX, 0xe601);
    for (unsigned i = 0; i < 12; i += 4) store_word(NAME + i, 0x41414141);
    port_call(NAME, 0xee01);
    store_word(NAME, 0x783a6d73); // "sm:x"
    store_word(NAME + 4, 0);
    port_call(NAME, 0xf201);
    assert(!worker_call(host, HEAP_SIZE, 0, UNIT, 0, 0, HEAP));
    store_word(HEAP + UNIT - 4, 0x3a6d7300);
    port_call(HEAP + UNIT - 3, 0xe601); // missing terminator across guard
    store_word(HEAP + UNIT - 4, 0x003a6d73);
    uint32_t handles[8] = {port_call(HEAP + UNIT - 4, 0)};
    store_word(NAME, 0x3a6d7300); // deliberately unaligned
    for (unsigned i = 1; i < 8; ++i) {
        handles[i] = port_call(NAME + 1, 0);
        assert(handles[i] != handles[i-1]);
    }
    port_call(NAME + 1, 0xce01);
    assert(!worker_call(host, CLOSE_HANDLE, handles[0], 0, 0, 0, 0));
    assert(!worker_call(host, CLOSE_HANDLE, handles[0], 0, 0, 0, 0xe401));
    uint32_t handle = port_call(NAME + 1, 0);
    assert(handle != handles[0]);
    assert(!worker_call(host, SEND, handles[0], 0, 0, 0, 0xe401));
    assert(!worker_call(host, SEND, 0x1001, 0, 0, 0, 0xe401));
    assert(!worker_call(host, START, handle, 0, 0, 0, 0xe401));
    uint32_t req[16] = {4, 0x8000000a, 1, 0, 0, 0, 0, 0, 0x49434653};
    const uint32_t invalid[][2] = {
        {0, 0x10004}, {1, 0x800003ff}, {1, 0x80000009}, {1, 0x8000040a},
        {2, 3}, {2, 0}, {8, 0}, {9, 2}, {10, 1}
    };
    for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
        uint32_t *field = req + invalid[i][0], old = *field;
        *field = invalid[i][1];
        check_rejected(tls, handle, req);
        *field = old;
    }
    store_word(tls + 0xfc, 123);
    store_word(tls + 0x100, 456);
    for (unsigned i = 0; i < 16; ++i) store_word(tls + i * 4, req[i]);
    assert(!worker_call(host, SEND, handle, 0, 0, 0, 0));
    const uint32_t response[] = {0, 8, 0, 0, 0x4f434653, 0, 0, 0, 0, 0};
    for (unsigned i = 0; i < 10; ++i) expect_word(tls + i * 4, response[i]);
    expect_word(tls + 0xfc, 123);
    expect_word(tls + 0x100, 456);
    check_rejected(tls, handle, req); // duplicate registration
    uint32_t get[16] = {4, 10, 0, 0, 0x49434653, 0, 1, 0, 0x65726f63};
    check_rejected(tls, handle, get); // no fabricated service
    store_word(tls, 5);
    store_word(tls + 4, 8);
    store_word(tls + 24, 3);
    assert(!worker_call(host, SEND, handle, 0, 0, 0, 0));
    expect_word(tls + 4, 9);
    expect_word(tls + 16, 0x4f434653);
    expect_word(tls + 32, 0);
    store_word(tls, 2);
    store_word(tls + 4, 0);
    assert(!worker_call(host, SEND, handle, 0, 0, 0, 0xf601));
    assert(!worker_call(host, SEND, handle, 0, 0, 0, 0xf601));
    assert(!worker_call(host, CLOSE_HANDLE, handle, 0, 0, 0, 0));
    assert(!worker_call(host, SEND, handle, 0, 0, 0, 0xe401));
    nxhost_arm32_close(host);
    for (unsigned i = 0; i < 2; ++i) {
        open_fixture(path, NX_A32_EXECUTE);
        assert(!worker_call(host, SEND, handles[1], 0, 0, 0, 0xe401));
        const char *err = worker_call(host, PORT + 48 + 16*i, 0, 0, 0, 0, 0);
        assert(err && !strcmp(err, "unhandled ARM32 SVC"));
        nxhost_arm32_close(host);
    }
    puts("PASS named port bounds, session lifetime, TLS registration, pointer buffer and unsupported IPC");
}

static uint64_t info(uint32_t type, uint32_t handle, uint64_t sub, uint32_t expected) {
    uint32_t in[4] = {(uint32_t)sub, type, handle, (uint32_t)(sub >> 32)}, result;
    assert(!nxhost_arm32_call(host, MAIN + 0xa00, in, NULL, NULL, &result));
    const uint8_t *out = nxhost_arm32_module(host, 0)->image + DATA + 448;
    assert(result == expected && word(out) == expected && word(out + 12) == in[3]);
    if (expected) assert(word(out + 4) == type && word(out + 8) == handle);
    return word(out + 4) | ((uint64_t)word(out + 8) << 32);
}

static void test_info(const char *path) {
    const uint32_t process = 0xffff8001u;
    const uint64_t pool = UINT64_C(0xcd500000);
    open_fixture(path, NX_A32_EXECUTE);
    info(11, process, 0, 0xe401);
    info(11, 0, 4, 0xee01);
    info(11, 0, UINT64_C(1) << 32, 0xee01);
    assert(!entropy_reads);
    for (unsigned i = 0; i < 4; ++i)
        assert(info(11, 0, i, 0) == UINT64_C(0xfedcba9800000001) + i);
    for (unsigned i = 4; i; --i)
        assert(info(11, 0, i - 1, 0) == UINT64_C(0xfedcba9800000000) + i);
    assert(entropy_reads == 4);
    info(18, 0xffff8000u, 0, 0xe401);
    info(18, process, UINT64_C(1) << 32, 0xe801);
    assert(!info(8, 0, 0, 0));
    uint64_t used = (1u << 20) + nxhost_arm32_module(host, 0)->image_bytes +
                    nxhost_arm32_module(host, 1)->image_bytes;
    const uint64_t expected[] = {
        15, UINT64_MAX, 0x20000000, 0x10000000, HEAP, 0xce000000, pool, used,
        0, 0, 0, 0, MAIN, 0xfe000000u - MAIN, 0x10000000, 0x10000000,
        0, 0, UINT64_C(0x0100000000010000), 0, 0x0b004000, pool, used, 1, 8
    };
    info(20, 0, 0, 0xe401);
    for (unsigned i = 0; i < sizeof expected / sizeof *expected; ++i) {
        if ((i >= 8 && i <= 11) || i == 19) continue;
        assert(info(i, process, 0, 0) == expected[i]);
    }
    uint32_t ctx = (uint32_t)info(20, process, 0, 0);
    expect_word(ctx + 0x1c0, 0);
    store_word(ctx + 0x1c0, 123);
    expect_word((uint32_t)info(20, process, 0, 0) + 0x1c0, 123);
    assert(!worker_call(host, HEAP_SIZE, 0, UNIT, 0, 0, HEAP));
    assert(info(7, process, 0, 0) == used + UNIT && info(22, process, 0, 0) == used + UNIT);
    assert(!worker_call(host, HEAP_SIZE, 0, 0, 0, 0, HEAP));
    assert(info(7, process, 0, 0) == used);
    assert(!worker_call(host, CREATE, 32, WORKER, OUTPUT, TOP, 0));
    assert(info(24, process, 0, 0) == 7);
    assert(!worker_call(host, CLOSE_HANDLE, 0x1002, 0, 0, 0, 0));
    assert(info(24, process, 0, 0) == 8);
    uint32_t in[4] = {0, 9, process, 0}, result;
    const char *err = nxhost_arm32_call(host, MAIN + 0xa00, in, NULL, NULL, &result);
    assert(err && !strcmp(err, "unhandled ARM32 SVC"));
    nxhost_arm32_close(host);
    open_fixture(path, NX_A32_EXECUTE);
    assert(info(11, 0, 0, 0) == UINT64_C(0xfedcba9800000005));
    expect_word((uint32_t)info(20, process, 0, 0) + 0x1c0, 0);
    in[1] = 11;
    in[2] = 0;
    err = nxhost_arm32_call(host, MAIN + 0xa30, in, NULL, NULL, &result);
    assert(err && !strcmp(err, "unhandled ARM32 SVC") && entropy_reads == 5);
    nxhost_arm32_close(host);
    puts("PASS GetInfo ARM32 pairs, per-process entropy, memory, context, thread slots and errors");
}

static void await_registration(uint32_t handle) {
    struct timespec until;
    assert(!clock_gettime(CLOCK_REALTIME, &until));
    until.tv_sec += 2;
    assert(!pthread_mutex_lock(&lock));
    while (parked != handle) assert(!pthread_cond_timedwait(&changed, &lock, &until));
    parked = 0;
    assert(!pthread_mutex_unlock(&lock));
}

static void park(unsigned i, uint32_t entry, uint32_t priority, uint32_t key) {
    uint32_t block = OUTPUT + 32*i, handle = 0x1002 + i;
    assert(!worker_call(host, CREATE, priority, entry, block, TOP + i*STEP_BYTES, 0));
    store_word(block + 4, MUTEX);
    store_word(block + 8, key);
    if (entry != LOCK_WORKER) store_word(MUTEX, handle);
    assert(!worker_call(host, START, handle, 0, 0, 0, 0));
    await_registration(handle);
    if (entry != LOCK_WORKER) {
        expect_word(key, 1);
        expect_word(MUTEX, 0);
    }
}

static void verify_owner(unsigned i, int more) {
    uint32_t block = OUTPUT + 32*i;
    assert(!wait_one(host, block));
    expect_word(block + 12, 0);
    expect_word(block + 16, (0x1002 + i) | (more ? CONTENDED : 0));
    assert(!worker_call(host, ARB_UNLOCK, MUTEX, 0, 0, 0, 0));
}

enum { SET_PRIO = MAIN + 0xc00, SET_CORE = SET_PRIO + 16, QUERY_OUT = MAIN + DATA + 96 };

static void change_priority(uint32_t handle, uint32_t priority, uint32_t result) {
    assert(!worker_call(host, SET_PRIO, handle, priority, QUERY_OUT, 0x55aa, result));
    expect_word(QUERY_OUT, priority);
    expect_word(QUERY_OUT + 4, 0x55aa);
}

static void check_priority(uint32_t handle, uint32_t priority) {
    assert(!worker_call(host, MAIN + 0x320, QUERY_OUT, handle, 0, 0, 0));
    expect_word(QUERY_OUT + 4, priority);
}

static void check_affinity(uint32_t handle, uint32_t core, uint32_t mask) {
    assert(!worker_call(host, MAIN + 0x340, QUERY_OUT, 0, handle, 0, 0));
    expect_word(QUERY_OUT + 4, core);
    expect_word(QUERY_OUT + 8, mask);
    expect_word(QUERY_OUT + 12, 0);
}

static void test_scheduling(const char *path) {
    const uint32_t self = 0xffff8000u;
    open_fixture(path, NX_A32_EXECUTE);
    change_priority(self, 0, 0);
    check_priority(0x1001, 0);
    change_priority(0x1001, 63, 0);
    change_priority(self, 64, 0xe001);
    change_priority(self, UINT32_MAX, 0xe001);
    change_priority(0xffff8001u, 1, 0xe401);
    check_priority(self, 63);
    assert(!worker_call(host, SET_CORE, self, 3, 10, 0, 0));
    check_affinity(0x1001, 3, 10);
    assert(!worker_call(host, MAIN + 0x360, QUERY_OUT, 0, 0, 0, 3));
    const uint32_t bad[][3] = {{3, 0, 0}, {1, 1, 0}, {4, 16, 0}, {0, 1, 1}, {-4u, 1, 0}};
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) {
        assert(!worker_call(host, SET_CORE, self, bad[i][0], bad[i][1], bad[i][2], 0xe201));
        check_affinity(self, 3, 10);
    }
    assert(!worker_call(host, SET_CORE, self, -3u, 9, 0, 0));
    check_affinity(self, 3, 9);
    assert(!worker_call(host, SET_CORE, self, -1u, 6, 0, 0));
    check_affinity(self, 1, 6);
    // Changing the main thread cannot change the process default CPU.
    assert(!worker_call(host, CREATE, 0xfffe0020u, WORKER, OUTPUT, TOP, 0));
    check_affinity(0x1002, 2, 4);
    assert(!worker_call(host, SET_CORE, 0x1002, 0, 3, 0, 0));
    check_affinity(0x1002, 0, 3);
    check_affinity(self, 1, 6);
    assert(!worker_call(host, SET_CORE, self, -2u, 0, 0, 0));
    check_affinity(self, 2, 4);
    assert(!worker_call(host, CLOSE_HANDLE, 0x1002, 0, 0, 0, 0));
    change_priority(0x1002, 12, 0xe401);
    assert(!worker_call(host, SET_CORE, 0x1002, 1, 2, 0, 0xe401));
    nxhost_arm32_close(host);

    open_fixture(path, NX_A32_EXECUTE);
    check_priority(self, 37);
    // Promote the last waiter before signaling. It must acquire first.
    park(0, CV_FOREVER, 22, KEY);
    park(1, CV_FOREVER, 31, KEY);
    park(2, CV_FOREVER, 40, KEY);
    change_priority(0x1004, 12, 0);
    check_priority(0x1004, 12);
    assert(!worker_call(host, CV_SIGNAL, KEY, 1, 0, 0, 0));
    verify_owner(2, 0);
    // Reprioritize contenders already queued for the mutex. A tie
    // preserves arrival order, even if priorities change more than once.
    store_word(MUTEX, 0x1001);
    assert(!worker_call(host, CV_SIGNAL, KEY, UINT32_MAX, 0, 0, 0));
    change_priority(0x1003, 14, 0);
    change_priority(0x1002, 14, 0);
    assert(!worker_call(host, ARB_UNLOCK, MUTEX, 0, 0, 0, 0));
    verify_owner(0, 1);
    verify_owner(1, 0);
    nxhost_arm32_close(host);
    for (unsigned i = 0; i < 2; ++i) {
        open_fixture(path, NX_A32_EXECUTE);
        const char *err = worker_call(host, SET_PRIO + 32 + 16*i, self, 1, 2, 0, 0);
        assert(err && !strcmp(err, "unhandled ARM32 SVC"));
        nxhost_arm32_close(host);
    }
    puts("PASS priority, live wait ordering, FIFO ties, affinity masks, NPDM default, invalid arguments and exact IDs");
}

static void test_condition(const char *path) {
    open_fixture(path, NX_A32_EXECUTE);
    store_word(MUTEX, 0x1001);
    store_word(KEY, 7);
    const uint32_t bad[] = {0, KEY+1, MAIN, UINT32_MAX-3, HEAP};
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) {
        assert(!worker_call(host, CV_SIGNAL, bad[i], 1, 0, 0, 0xe601));
        assert(!worker_call(host, CV_WAIT, MUTEX, bad[i], 0x1001, 0, 0xe601));
        assert(!worker_call(host, ARB_UNLOCK, bad[i], 0, 0, 0, 0xe601));
    }
    assert(!worker_call(host, CV_WAIT, MUTEX, MUTEX, 0x1001, 0, 0xe601));
    expect_word(MUTEX, 0x1001);
    expect_word(KEY, 7);
    assert(!worker_call(host, CV_SIGNAL, KEY, 1, 0, 0, 0));
    expect_word(KEY, 0);
    assert(!worker_call(host, CV_WAIT, MUTEX, KEY, 0x1001, 0, 0xea01));
    expect_word(MUTEX, 0);
    store_word(MUTEX, 0x1001);
    uint64_t start = test_ns();
    assert(!worker_call(host, CV_WAIT, MUTEX, KEY, 0x1001, 1000000, 0xea01));
    assert(test_ns() - start >= 1000000);
    expect_word(MUTEX, 0);
    expect_word(KEY, 0);
    assert(!worker_call(host, ARB_LOCK, 0x1002, MUTEX, 0x1001, 0, 0));
    store_word(MUTEX, CONTENDED | 0x1234);
    assert(!worker_call(host, ARB_LOCK, 0x1234, MUTEX, 0x1001, 0, 0xe401));

    park(0, CV_WORKER, 33, KEY);
    park(1, CV_WORKER, 24, KEY);
    park(2, CV_WORKER, 24, KEY);
    park(3, CV_FOREVER, 20, OTHER);
    // Already queued mutex waiter wins a tie against a signaled peer.
    store_word(MUTEX, CONTENDED | 0x1001);
    park(4, LOCK_WORKER, 24, 0);
    assert(!worker_call(host, CV_SIGNAL, KEY, 1, 0, 0, 0));
    expect_word(KEY, 1);
    expect_word(OTHER, 1);
    assert(!worker_call(host, ARB_UNLOCK, MUTEX, 0, 0, 0, 0));
    verify_owner(4, 1);
    verify_owner(1, 0);
    expect_word(MUTEX, 0);
    // Hold the lock until both remaining waiters have been requeued.
    store_word(MUTEX, 0x1001);
    assert(!worker_call(host, CV_SIGNAL, KEY, UINT32_MAX, 0, 0, 0));
    expect_word(KEY, 0);
    expect_word(MUTEX, CONTENDED | 0x1001);
    assert(!worker_call(host, ARB_UNLOCK, MUTEX, 0, 0, 0, 0));
    verify_owner(2, 1);
    verify_owner(0, 0);
    expect_word(OTHER, 1);
    assert(!worker_call(host, CV_SIGNAL, OTHER, 0, 0, 0, 0));
    verify_owner(3, 0);
    expect_word(OTHER, 0);
    nxhost_arm32_close(host);

    open_fixture(path, NX_A32_EXECUTE);
    park(0, CV_FOREVER, 31, KEY);
    store_word(MUTEX, CONTENDED | 0x1001);
    park(1, LOCK_WORKER, 30, 0);
    start = test_ns();
    nxhost_arm32_close(host);
    assert(test_ns() - start < 2000000000);
    puts("PASS process-wide keys, timeout, priority, FIFO, contended handoff and shutdown");
}

static int registered;

void a32_test_wait_registered(uint32_t caller, uint32_t count) {
    if (caller != 0x1003 || count != 1) return;
    assert(!pthread_mutex_lock(&lock));
    registered = 1;
    assert(!pthread_cond_broadcast(&changed));
    assert(!pthread_mutex_unlock(&lock));
}

enum {
    XFER = MAIN + 0xd00, MAKE_EVENT = XFER + 0x20, SIGNAL_EVENT = XFER + 0x30,
    CLEAR_EVENT = XFER + 0x40, RESET_EVENT = XFER + 0x50, ADDRESS_WAIT = XFER + 0x60,
    ADDRESS_SIGNAL = XFER + 0x70, ADDRESS_WORKER = XFER + 0x80
};

static uint32_t kernel_result(uint32_t pc, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    uint32_t args[] = {a, b, c, d}, value;
    assert(!nxhost_arm32_call(host, pc, args, NULL, NULL, &value));
    return value;
}

static void test_transfer(const char *path) {
    open_fixture(path, NX_A32_EXECUTE);
    assert(kernel_result(HEAP_SIZE, 0, UNIT, 0, 0) == HEAP);
    store_word(HEAP, 73);
    assert(kernel_result(XFER, 0, HEAP+1, BLOCK_BYTES, 0) == 0xcc01);
    assert(kernel_result(XFER, 0, HEAP, 0, 0) == 0xca01);
    assert(kernel_result(XFER, 0, HEAP, BLOCK_BYTES, 2) == 0xd801);
    assert(kernel_result(XFER, 0, MAIN, BLOCK_BYTES, 0) == 0xd401);
    assert(kernel_result(XFER, 0, HEAP, 0xfffff000u, 0) == 0xd401);
    uint32_t previous = 0;
    for (unsigned perm = 0; perm <= 3; ++perm) {
        if (perm == 2) continue;
        uint32_t h = kernel_result(XFER, 0, HEAP, BLOCK_BYTES, perm);
        assert(h > 0x38000000 && h != previous);
        assert(region(host, HEAP, HEAP, BLOCK_BYTES, 5, 1, perm));
        assert(kernel_result(PERMISSION, HEAP, BLOCK_BYTES, 3, 0) == 0xd401);
        assert(kernel_result(MOVE, DEST, HEAP, BLOCK_BYTES, 0) == 0xd401);
        assert(kernel_result(XFER, 0, HEAP, BLOCK_BYTES*2, 3) == 0xd401);
        assert(kernel_result(HEAP_SIZE, 0, 0, 0, 0) == 0xd401);
        assert(kernel_result(QUERY, HEAP, 0, HEAP, 0) == (perm == 3 ? 0 : 0xe601));
        assert(!kernel_result(CLOSE_HANDLE, h, 0, 0, 0));
        assert(kernel_result(CLOSE_HANDLE, h, 0, 0, 0) == 0xe401);
        assert(region(host, HEAP, HEAP, UNIT, 5, 0, 3));
        if (perm != 3) expect_word(HEAP, 73);
        previous = h;
    }
    uint32_t handles[32];
    for (unsigned i = 0; i < 32; ++i) {
        handles[i] = kernel_result(XFER, 0, HEAP + BLOCK_BYTES*i, BLOCK_BYTES, 3);
        assert(handles[i] > previous);
    }
    assert(kernel_result(XFER, 0, HEAP + BLOCK_BYTES*32, BLOCK_BYTES, 3) == 0xce01);
    for (unsigned i = 0; i < 32; ++i) assert(!kernel_result(CLOSE_HANDLE, handles[i], 0, 0, 0));
    // Transfer memory (including perm=0/1) must succeed while another worker is live,
    // while SetMemoryPermission / heap shrink still enforce exclusive_memory().
    store_word(HEAP, 73);
    assert(!worker_call(host, CREATE, 30, PARK, OUTPUT, TOP, 0));
    assert(!worker_call(host, START, 0x1002, 0, 0, 0, 0));
    uint32_t h0 = kernel_result(XFER, 0, HEAP, BLOCK_BYTES, 0);
    assert(h0 > previous);
    assert(region(host, HEAP, HEAP, BLOCK_BYTES, 5, 1, 0));
    uint32_t h1 = kernel_result(XFER, 0, HEAP + BLOCK_BYTES, BLOCK_BYTES, 1);
    assert(h1 > h0);
    assert(region(host, HEAP + BLOCK_BYTES, HEAP + BLOCK_BYTES, BLOCK_BYTES, 5, 1, 1));
    assert(kernel_result(XFER, 0, HEAP, BLOCK_BYTES, 3) == 0xd401);
    assert(kernel_result(PERMISSION, HEAP + BLOCK_BYTES*2, BLOCK_BYTES, 1, 0) == 0xfa01);
    assert(!kernel_result(CLOSE_HANDLE, h0, 0, 0, 0));
    assert(!kernel_result(CLOSE_HANDLE, h1, 0, 0, 0));
    assert(region(host, HEAP, HEAP, UNIT, 5, 0, 3));
    expect_word(HEAP, 73);
    assert(!worker_call(host, CANCEL, 0x1002, 0, 0, 0, 0));
    assert(!wait_one(host, OUTPUT));
    assert(!kernel_result(CLOSE_HANDLE, 0x1002, 0, 0, 0));
    assert(kernel_result(HEAP_SIZE, 0, 0, 0, 0) == HEAP);
    nxhost_arm32_close(host);
    puts("PASS transfer permissions, concurrent worker pinning, range validation, overlap, exhaustion, close and heap restoration");
}

static void test_events(const char *path) {
    open_fixture(path, NX_A32_EXECUTE);
    assert(!kernel_result(MAKE_EVENT, 0, 0, 0, OUTPUT));
    uint32_t w = kernel_result(LOAD, OUTPUT, 0, 0, 0);
    uint32_t r = kernel_result(LOAD, OUTPUT+4, 0, 0, 0);
    assert(w != r && r && w);
    assert(kernel_result(SIGNAL_EVENT, r, 0, 0, 0) == 0xe401);
    assert(kernel_result(RESET_EVENT, w, 0, 0, 0) == 0xe401);
    assert(kernel_result(RESET_EVENT, r, 0, 0, 0) == 0xfa01);
    assert(kernel_result(WAIT, 0, OUTPUT, 1, 0) == 0xe401);
    assert(kernel_result(WAIT, 0, OUTPUT+4, 1, 0) == 0xea01);
    assert(!kernel_result(SIGNAL_EVENT, w, 0, 0, 0));
    assert(kernel_result(WAIT_PAIR, 0, 0x1001, r, 0) == 0x10000);
    assert(!kernel_result(WAIT, 0, OUTPUT+4, 1, 0));
    assert(!kernel_result(RESET_EVENT, r, 0, 0, 0));
    assert(!kernel_result(SIGNAL_EVENT, w, 0, 0, 0));
    assert(!kernel_result(CLEAR_EVENT, w, 0, 0, 0));
    // A registered waiter retains a read reference after its handle closes.
    assert(!kernel_result(CREATE, 31, WORKER, OUTPUT+128, TOP));
    store_word(OUTPUT, r);
    assert(!kernel_result(CREATE, 31, WAIT_PEER, OUTPUT+64, TOP+STEP_BYTES));
    registered = 0;
    assert(!kernel_result(START, 0x1003, 0, 0, 0));
    struct timespec until;
    assert(!clock_gettime(CLOCK_REALTIME, &until));
    until.tv_sec += 2;
    assert(!pthread_mutex_lock(&lock));
    while (!registered) assert(!pthread_cond_timedwait(&changed, &lock, &until));
    assert(!pthread_mutex_unlock(&lock));
    assert(!kernel_result(CLOSE_HANDLE, r, 0, 0, 0));
    assert(!kernel_result(SIGNAL_EVENT, w, 0, 0, 0));
    assert(!kernel_result(CLEAR_EVENT, w, 0, 0, 0));
    assert(!kernel_result(CLOSE_HANDLE, w, 0, 0, 0));
    assert(!wait_one(host, OUTPUT+64));
    expect_word(OUTPUT+68, 0);
    assert(kernel_result(WAIT, 0, OUTPUT, 1, 0) == 0xe401);
    for (unsigned i = 0; i < 32; ++i) assert(!kernel_result(MAKE_EVENT, 0, 0, 0, OUTPUT));
    assert(kernel_result(MAKE_EVENT, 0, 0, 0, OUTPUT) == 0xce01);
    expect_word(OUTPUT, 0);
    expect_word(OUTPUT+4, 0);
    nxhost_arm32_close(host);
    puts("PASS event endpoint rights, mixed waits, reset, clear, retained references and limits");
}

static void test_addresses(const char *path) {
    open_fixture(path, NX_A32_EXECUTE);
    store_word(KEY, 7);
    assert(kernel_result(ADDRESS_WAIT, KEY, 2, 6, 0) == 0xfa01);
    assert(kernel_result(ADDRESS_WAIT, KEY, 1, 8, 0) == 0xea01);
    expect_word(KEY, 6);
    assert(kernel_result(ADDRESS_WAIT, KEY, 0, 7, 100000) == 0xea01);
    assert(kernel_result(ADDRESS_SIGNAL, KEY, 1, 5, 1) == 0xfa01);
    assert(!kernel_result(ADDRESS_SIGNAL, KEY, 2, 6, 1));
    expect_word(KEY, 7);
    assert(kernel_result(ADDRESS_WAIT, KEY+1, 2, 0, 0) == 0xcc01);
    assert(kernel_result(ADDRESS_SIGNAL, MAIN, 1, 0, 0) == 0xe601);
    assert(kernel_result(ADDRESS_WAIT, KEY, 9, 0, 0) == 0xf001);
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t block = OUTPUT + i*32;
        assert(!kernel_result(CREATE, i ? 14 : 31, ADDRESS_WORKER, block, TOP + i*STEP_BYTES));
        store_word(block+4, KEY);
        assert(!kernel_result(START, 0x1002+i, 0, 0, 0));
        await_registration(0x1002+i);
    }
    assert(!kernel_result(ADDRESS_SIGNAL, KEY, 2, 7, 1));
    expect_word(KEY, 7);
    assert(!wait_one(host, OUTPUT+32));
    expect_word(OUTPUT+40, 0);
    assert(kernel_result(WAIT, 0, OUTPUT, 1, 0) == 0xea01);
    assert(!kernel_result(ADDRESS_SIGNAL, KEY, 2, 7, 0));
    expect_word(KEY, 5);
    assert(!wait_one(host, OUTPUT));
    assert(!wait_one(host, OUTPUT+64));
    expect_word(OUTPUT+8, 0);
    expect_word(OUTPUT+72, 0);
    nxhost_arm32_close(host);
    for (unsigned i = 0; i < 3; ++i) {
        open_fixture(path, NX_A32_EXECUTE);
        const char *err = worker_call(host, XFER+0xb0+16*i, 0, 0, 0, 0, 0);
        assert(err && !strcmp(err, "unhandled ARM32 SVC"));
        nxhost_arm32_close(host);
    }
    puts("PASS address compare, decrement, timeout, priority, FIFO, wake counts and exact SVC IDs");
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

#ifdef NX_ARM32_LAUNCH_FIXTURE
static void test_startup(void) {
    const struct { const char *dir; const NxArm32Pin *pin; unsigned steps; const char *error; } cases[] = {
        {"boot", &boot, 11, NULL},
        {"misplaced", &misplaced, 0, "missing or invalid ARM32 startup function"},
        {"object", &object, 0, "missing or invalid ARM32 startup function"},
        {"noentry", &noentry, 0, "missing ARM32 startup exports"},
        {"badinit", &badinit, 0, "invalid ARM32 module initializer"},
        {"early", &early, 3, "ARM32 thread exited during initialization"}
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        NxArm32 *h = NULL;
        assert(!a32_open_package(cases[i].dir, cases[i].pin, &h));
        const char *err = a32_run_main(h);
        assert(cases[i].error ? err && !strcmp(err, cases[i].error) : !err);
        assert(a32_run_main(h));
        assert(word(nxhost_arm32_module(h, 0)->image + 0x8080) == cases[i].steps);
        nxhost_arm32_close(h);
    }
    puts("PASS SDK order, TLS, main handle, arguments, constructors, missing or invalid exports and early exit");
}
#endif

int main(void) {
    alarm(30);
#ifdef __APPLE__
    test_host_pages("code/arm32.pack");
#endif
#ifdef NX_A32_SYNC_TEST
    test_sm("code/arm32.pack");
    test_lm("code/arm32.pack");
    test_fsp("code/arm32.pack");
    test_storage();
    test_save_fs("code/arm32.pack");
    test_transfer("code/arm32.pack");
    test_events("code/arm32.pack");
    test_addresses("code/arm32.pack");
    test_info("code/arm32.pack");
    test_scheduling("code/arm32.pack");
    test_condition("code/arm32.pack");
    test_close_during_wait("code/arm32.pack");
#endif
    const char *path = "code/arm32.pack";
#ifdef NX_ARM32_LAUNCH_FIXTURE
    test_startup();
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
    open_fixture(path, NX_A32_EXECUTE);
    const char *calls_err = check_calls(host);
    if (calls_err) fprintf(stderr, "%s\n", calls_err);
    assert(!calls_err);
    nxhost_arm32_close(host);
    puts("PASS calls and returns: nesting, recursion past the ring, unwinding, register calls, flags, conditional calls");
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
