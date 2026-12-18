// Opt-in counters for memory-region scans. Report completed calls in elapsed windows.
#pragma once
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

typedef struct {
    uint64_t matches, rebuilds, fallbacks, wait_ns, hold_ns;
} DirtyScanDetail;

typedef struct {
    pthread_mutex_t lock;
    uint64_t started_ms, scans, visits, max_visits, adds;
    DirtyScanDetail detail;
} DirtyScanStats;

static inline uint64_t dirty_scan_interval(void) {
    const char *value = getenv("DM_DIRTY_STATS");
    if (!value || *value < '1' || *value > '9') return 0;
    char *end;
    unsigned long ms = strtoul(value, &end, 10);
    return !*end && ms <= 3600000 ? ms : 0;
}

static inline void dirty_scan_record_detail(DirtyScanStats *s, uint64_t interval, const char *name,
                                     int scanned, unsigned visits, unsigned live, unsigned slots, const DirtyScanDetail *detail) {
    pthread_mutex_lock(&s->lock);
    if (scanned) {
        ++s->scans;
        s->visits += visits;
        if (visits > s->max_visits) s->max_visits = visits;
    } else {
        ++s->adds;
    }
    if (detail) {
        s->detail.matches += detail->matches;
        s->detail.rebuilds += detail->rebuilds;
        s->detail.fallbacks += detail->fallbacks;
        s->detail.wait_ns += detail->wait_ns;
        s->detail.hold_ns += detail->hold_ns;
    }
    struct timespec ts;
    if (!clock_gettime(CLOCK_MONOTONIC, &ts)) {
        uint64_t ms = (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
        if (!s->started_ms) s->started_ms = ms;
        if (ms - s->started_ms >= interval) {
            fprintf(stderr, "[dirty-scan] %s ms=%llu scans=%llu visits=%llu maxVisits=%llu live=%u slots=%u addCommandMemory=%llu matches=%llu rebuilds=%llu fallbacks=%llu waitNs=%llu holdNs=%llu\n",
                    name, (unsigned long long)(ms - s->started_ms), (unsigned long long)s->scans,
                    (unsigned long long)s->visits, (unsigned long long)s->max_visits, live, slots,
                    (unsigned long long)s->adds,
                    (unsigned long long)s->detail.matches, (unsigned long long)s->detail.rebuilds,
                    (unsigned long long)s->detail.fallbacks, (unsigned long long)s->detail.wait_ns,
                    (unsigned long long)s->detail.hold_ns);
            s->started_ms = ms;
            s->scans = s->visits = s->max_visits = s->adds = 0;
            s->detail = (DirtyScanDetail){0};
        }
    }
    pthread_mutex_unlock(&s->lock);
}

static inline void dirty_scan_record(DirtyScanStats *s, uint64_t interval, const char *name,
                                     int scanned, unsigned visits, unsigned live, unsigned slots) {
    dirty_scan_record_detail(s, interval, name, scanned, visits, live, slots, NULL);
}
