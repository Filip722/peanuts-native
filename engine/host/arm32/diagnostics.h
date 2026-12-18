#pragma once
#include <stdint.h>

// Short boot trace. The bridge counts presents from 1, replay uses the
// submission's own frame number. A command list can be reused or never run.
enum { A32_DIAG_LIMIT = 600 };
static inline int a32_diag_report(uint64_t frame) {
    return frame && frame <= A32_DIAG_LIMIT && (frame <= 3 || frame % 15 == 0);
}

// Correlate the same native handle or backing address across threads without
// printing pointers. Only the log uses the short ID, never a lookup or replay.
static inline uint32_t a32_diag_id(uint64_t value) {
    value = (value ^ (value >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    value = (value ^ (value >> 27)) * UINT64_C(0x94d049bb133111eb);
    return (uint32_t)(value ^ (value >> 31));
}

typedef struct {
    uint64_t direct, nested;
    unsigned links, unknown;
} A32ListCounts;

typedef struct {
    uint64_t handle;
    A32ListCounts counts;
    unsigned generation, present, refs, submits;
} A32ListRecord;

typedef struct {
    unsigned nulls, reused, unreferenced, evictions, missed, resubmits;
    unsigned linked, sampled;
    uint64_t unreferenced_draws, submitted_direct, submitted_nested;
} A32ListStats;

typedef struct {
    uint64_t find_ns, translate_ns;
    unsigned finds, translations, virtual_hits;
    unsigned draws, ends, calls, copies, submits, handles;
    unsigned rt, binds, programs, disable, conditional;
    unsigned cmd_mem_adds, ctl_mem_adds;
    unsigned cmd_used_q, cmd_used_zero, ctl_used_q, ctl_used_zero, cmd_free_q, ctl_free_q;
    unsigned submits_zero, end_tag1, end_tag2, guest_cb_mutated, guest_ctl_mutated;
    unsigned cmd_init_ro, cmd_init_wr, cmd_fini_ro, cmd_fini_wr;
    unsigned cmd_retired, cmd_freed, cmd_pin_skips;
    A32ListStats lists;
} A32RecordStats;

typedef struct {
    uint64_t start, cpu_start, hle, lock, wait, svc, sync;
    unsigned calls, services;
} A32ThreadStats;
