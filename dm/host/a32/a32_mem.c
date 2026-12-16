/* See a32_mem.h. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include "a32_mem.h"

#define TOP 0x100000000ull

static int by_size(const void *a, const void *b) {
    const a32_gap *x = a, *y = b;
    uint32_t sx = x->hi - x->lo, sy = y->hi - y->lo;
    return sx < sy ? 1 : sx > sy ? -1 : (x->lo > y->lo) - (x->lo < y->lo);
}

int a32_mem_gaps(a32_gap *out, int max) {
    FILE *f = fopen("/proc/self/maps", "r");
    if (!f) return 0;
    int n = 0;
    unsigned long long prev = A32_MEM_FLOOR, lo, hi;
    char line[512];
    for (;;) {
        int got = fgets(line, sizeof line, f) && sscanf(line, "%llx-%llx", &lo, &hi) == 2;
        if (!got) lo = hi = TOP;
        if (lo > prev && prev < TOP && n < max) {
            unsigned long long end = lo < TOP ? lo : TOP;
            if (end > prev) out[n++] = (a32_gap){(uint32_t)prev, end == TOP ? 0xFFFFF000u : (uint32_t)end};
        }
        if (hi > prev) prev = hi;
        if (!got || prev >= TOP) break;
    }
    fclose(f);
    qsort(out, (size_t)n, sizeof *out, by_size);
    return n;
}

uint32_t a32_mem_reserve(uint32_t size, uint32_t align) {
    if (!size || !align || (align & (align - 1))) return 0;
    for (int tries = 0; tries < 8; tries++) {   /* another thread may map into a range between reading maps and mmap */
        a32_gap g[256];
        int n = a32_mem_gaps(g, 256), raced = 0;
        for (int i = n - 1; i >= 0; i--) {   /* the smallest range it fits in: the largest one is the game's heap */
            uint64_t a = ((uint64_t)g[i].lo + align - 1) & ~(uint64_t)(align - 1);
            if (a + size > g[i].hi) continue;
            void *p = mmap((void *)(uintptr_t)a, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
            if (p == (void *)(uintptr_t)a) return (uint32_t)a;
            if (p != MAP_FAILED) munmap(p, size);   /* an old kernel without NOREPLACE placed it elsewhere */
            if (p == MAP_FAILED && errno == EEXIST) { raced = 1; break; }
        }
        if (!raced) return 0;
    }
    return 0;
}

int a32_mem_commit(uint32_t addr, uint32_t size, int prot) {
    return mprotect((void *)(uintptr_t)addr, size, prot);
}
