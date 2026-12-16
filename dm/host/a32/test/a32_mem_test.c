// Device test of the a32 guest regions below 4 GB (dm/host/a32/test/build.sh).
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include "../a32_mem.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void) {
    a32_gap g[64];
    int n = a32_mem_gaps(g, 64);
    CHECK(n > 0, "no free range below 4 GB");
    for (int i = 0; i < n; i++) {
        CHECK(g[i].hi > g[i].lo && (uint64_t)g[i].hi <= 0x100000000ull && g[i].lo >= A32_MEM_FLOOR, "gap %d %#x-%#x", i, g[i].lo, g[i].hi);
        if (i) CHECK(g[i].hi - g[i].lo <= g[i - 1].hi - g[i - 1].lo, "gaps not largest first at %d", i);
    }
    printf("largest free range below 4 GB: %#x-%#x (%u MB), %d ranges\n", g[0].lo, g[0].hi, (g[0].hi - g[0].lo) >> 20, n);

    // something already mapped where the first reservation would go is left alone
    uint32_t first = (g[0].lo + 0x1FFFFF) & ~0x1FFFFFu;
    char *pre = mmap((void *)(uintptr_t)first, 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    CHECK(pre == (void *)(uintptr_t)first, "pre-map");
    strcpy(pre, "mine");

    uint32_t a = a32_mem_reserve(64u << 20, 0x200000), b = a32_mem_reserve(64u << 20, 0x200000);
    CHECK(a && b && a != b, "reserve: %#x %#x", a, b);
    CHECK(a % 0x200000 == 0 && b % 0x200000 == 0, "alignment %#x %#x", a, b);
    CHECK(!(a < first + 0x10000 && first < a + (64u << 20)) && !(b < first + 0x10000 && first < b + (64u << 20)), "overlaps the pre-map");
    CHECK(!(a < b + (64u << 20) && b < a + (64u << 20)), "the two reservations overlap");
    CHECK(strcmp(pre, "mine") == 0, "pre-map clobbered");

    CHECK(a32_mem_commit(a + 0x1000, 0x2000, PROT_READ | PROT_WRITE) == 0, "commit");
    volatile uint32_t *p = (uint32_t *)(uintptr_t)(a + 0x1000);
    p[0] = 0x12345678; p[0x7FF] = 0x9ABCDEF0;
    CHECK(p[0] == 0x12345678 && p[0x7FF] == 0x9ABCDEF0, "committed memory");
    n = a32_mem_gaps(g, 64);
    CHECK(a32_mem_reserve(g[0].hi - g[0].lo + 0x400000, 0x200000) == 0, "a reservation larger than every free range must fail");

    // a reservation takes the smallest range it fits in: the largest stays whole for the heap
    n = a32_mem_gaps(g, 64);
    uint32_t split = (g[0].lo + (96u << 20) + 0x1FFFFF) & ~0x1FFFFFu;   // cuts about 96 MB off the largest range
    CHECK(mmap((void *)(uintptr_t)split, 0x1000, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == (void *)(uintptr_t)split, "split");
    a32_gap cut = {g[0].lo, split};
    n = a32_mem_gaps(g, 64); a32_gap large = g[0];
    uint32_t c = a32_mem_reserve(80u << 20, 0x200000);
    CHECK(c && !(c >= large.lo && c < large.hi) && (c >= cut.lo && c < cut.hi), "80 MB at %#x: want it in %#x-%#x, not in the largest range %#x-%#x", c, cut.lo, cut.hi, large.lo, large.hi);

    printf(fails ? "FAIL (%d)\n" : "PASS\n", fails);
    return fails != 0;
}
