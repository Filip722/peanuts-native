// Per-thread, opt-in timing for NVN writer acquisitions.
#pragma once
#include <stdint.h>

typedef enum { WR_DIRECT, WR_RETRY, WR_COMPLETE, WR_PHASES } WriterPhase;

typedef struct {
    unsigned calls, acquisitions;
    uint64_t wait_ns, hold_ns, max_hold_ns, retired_ns;
} WriterTotals;

typedef struct {
    uint64_t held_since, wait_ns, hold_ns;
    unsigned acquisitions;
} WriterSpan;

static inline void writer_acquired(WriterSpan *span, uint64_t requested, uint64_t acquired) {
    span->wait_ns += acquired - requested;
    span->held_since = acquired;
    ++span->acquisitions;
}

static inline void writer_pause(WriterSpan *span, uint64_t now) {
    span->hold_ns += now - span->held_since;
    span->held_since = 0;
}

static inline void writer_record(WriterTotals *totals, const WriterSpan *span, uint64_t retired_ns) {
    ++totals->calls;
    totals->acquisitions += span->acquisitions;
    totals->wait_ns += span->wait_ns;
    totals->hold_ns += span->hold_ns;
    if (span->hold_ns > totals->max_hold_ns) totals->max_hold_ns = span->hold_ns;
    totals->retired_ns += retired_ns;
}
