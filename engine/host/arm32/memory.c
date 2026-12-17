// Only data pages in the host's privately reserved window can change protection.
#include "memory.h"
#define DM_ARM32_IMPL
#include "arm32.h"
#include <string.h>
#include <sys/mman.h>

enum {
    FREE, TEXT, RODATA, DATA, STACK_PAGE, TLS_PAGE, HEAP_NONE, HEAP_R, HEAP_RW,
    BORROWED, MOVED, PIN_NONE, PIN_R, PIN_RW
};
enum {
    BAD_SIZE = 0xca01, BAD_ADDRESS = 0xcc01, NO_RESOURCES = 0xce01,
    NO_MEMORY = 0xd001, BAD_RANGE = 0xd401, BAD_PERMISSION = 0xd801,
    BAD_DEST = 0xdc01, LIMIT = 0x10801
};
static const uint8_t permissions[] = {0, 5, 1, 3, 3, 3, 0, 1, 3, 0, 3, 0, 1, 3};
static const uint8_t types[] = {0, 3, 3, 4, 0x0b, 0x0c, 5, 5, 5, 5, 0x0b, 5, 5, 5};

static int within(uint32_t start, uint32_t length, uint32_t addr, uint32_t bytes) {
    return addr >= start && bytes <= length && addr - start <= length - bytes;
}

// All callers pass validated page-aligned ranges. The guest page size
// stays fixed even on hosts with a larger protection granularity.
static void mark(A32Memory *m, uint32_t base, uint32_t size, uint8_t kind) {
    memset(m->kind + base / A32_PAGE, kind, size / A32_PAGE);
}

void a32_mem_module(A32Memory *m, uint32_t addr, uint32_t bytes, unsigned segment) {
    mark(m, addr, (bytes + A32_PAGE - 1) & ~(A32_PAGE - 1u), TEXT + segment);
}

void a32_mem_thread(A32Memory *m, uint32_t top, uint32_t size, uint32_t tls, int add) {
    // A borrowed stack stays mapped until an explicit UnmapMemory.
    if (size) mark(m, top - size, size, add ? STACK_PAGE : FREE);
    mark(m, tls, 16384, add ? TLS_PAGE : FREE);
}

A32Move *a32_mem_stack(A32Memory *m, uint32_t top) {
    for (unsigned i = 0; i < A32_MOVES; ++i) {
        A32Move *v = &m->moves[i];
        if (v->size && top > v->dst && top <= v->dst + v->size) return v;
    }
    return NULL;
}

int a32_mem_free(const A32Memory *m, uint32_t addr, uint32_t bytes) {
    if (!bytes || bytes - 1 > UINT32_MAX - addr) return 0;
    uint32_t last = (addr + (bytes - 1)) / A32_PAGE;
    for (uint32_t i = addr / A32_PAGE; i <= last; ++i)
        if (m->kind[i] != FREE) return 0;
    return 1;
}

// Module bounds and the calling thread's private stack/TLS are checked
// separately. This function covers dynamic heap and MapMemory ranges.
int a32_mem_access(const A32Memory *m, uint32_t addr, uint32_t bytes, int write) {
    if (!bytes || bytes - 1 > UINT32_MAX - addr) return 0;
    uint32_t last = (addr + (bytes - 1)) / A32_PAGE;
    for (uint32_t i = addr / A32_PAGE; i <= last; ++i) {
        uint8_t k = m->kind[i];
        if (k != HEAP_RW && k != PIN_RW && k != MOVED && (write || (k != HEAP_R && k != PIN_R))) return 0;
    }
    return 1;
}

// Lock-free fast check for exact 4 KiB-aligned page kinds (heap, stack, moved stack, pinned transfer).
// Callers must hold gfx_lock (rdlock or wrlock); all mutators of m->kind hold wrlock(&gfx_lock).
int a32_mem_fast_ok(const A32Memory *m, uint32_t addr, uint32_t bytes, int write) {
    if (!bytes || bytes - 1 > UINT32_MAX - addr) return 0;
    uint32_t first = addr / A32_PAGE;
    uint32_t last = (addr + (bytes - 1)) / A32_PAGE;
    if (first == last) {
        uint8_t k = m->kind[first];
        return k == HEAP_RW || k == STACK_PAGE || k == MOVED || PIN_RW == k ||
               (!write && (k == HEAP_R || k == PIN_R));
    }
    if (last - first > 16u) return 0;
    for (uint32_t i = first; i <= last; ++i) {
        uint8_t k = m->kind[i];
        if (k != HEAP_RW && k != STACK_PAGE && k != MOVED && k != PIN_RW &&
            (write || (k != HEAP_R && k != PIN_R))) return 0;
    }
    return 1;
}

static int pinned(const A32Memory *m, uint32_t addr, uint32_t bytes) {
    const uint8_t *k = m->kind + addr / A32_PAGE;
    for (uint32_t i = 0; i < bytes / A32_PAGE; ++i)
        if (k[i] == BORROWED || k[i] >= PIN_NONE) return 1;
    return 0;
}

static uint32_t resize(A32Memory *m, uint32_t size) {
    if (size % (2u << 20)) return BAD_SIZE;
    if (size > ARM32_HEAP_SIZE) return NO_MEMORY;
    if (size > m->pool) return LIMIT;
    if (size == m->heap) return 0;
    if (size > m->heap) {
        uint32_t base = ARM32_HEAP_START + m->heap, bytes = size - m->heap;
        if (mprotect(m->window + base, bytes, PROT_READ | PROT_WRITE)) return NO_MEMORY;
        mark(m, base, bytes, HEAP_RW);
    } else {
        uint32_t base = ARM32_HEAP_START + size, bytes = m->heap - size;
        if (pinned(m, base, bytes)) return BAD_RANGE;
        // Replace only the discarded tail inside our own reservation. Later
        // growth must see zero pages even if the tail had mixed permissions.
        if (mmap(m->window + base, bytes, PROT_NONE, MAP_ANON | MAP_PRIVATE | MAP_FIXED,
                 -1, 0) == MAP_FAILED) {
            m->failed = 1;
            return NO_MEMORY;
        }
        mark(m, base, bytes, FREE);
    }
    m->heap = size;
    return 0;
}

static uint32_t protect_heap(A32Memory *m, uint32_t addr, uint32_t bytes, uint32_t perm) {
    if (addr % A32_PAGE) return BAD_ADDRESS;
    if (!bytes || bytes % A32_PAGE) return BAD_SIZE;
    if (perm != 0 && perm != 1 && perm != 3) return BAD_PERMISSION;
    if (!within(ARM32_HEAP_START, m->heap, addr, bytes) ||
        (addr | bytes) % m->host_page ||
        pinned(m, addr, bytes)) return BAD_RANGE;
    int flags = perm == 3 ? PROT_READ | PROT_WRITE : perm == 1 ? PROT_READ : PROT_NONE;
    if (mprotect(m->window + addr, bytes, flags)) {
        // A failed multi-page protection change may leave a partial result.
        m->failed = 1;
        return NO_MEMORY;
    }
    mark(m, addr, bytes, perm == 3 ? HEAP_RW : perm == 1 ? HEAP_R : HEAP_NONE);
    return 0;
}

uint32_t a32_mem_pin(A32Memory *m, uint32_t addr, uint32_t bytes, uint32_t perm) {
    if (addr % A32_PAGE) return BAD_ADDRESS;
    if (!bytes || bytes % A32_PAGE) return BAD_SIZE;
    if (perm != 0 && perm != 1 && perm != 3) return BAD_PERMISSION;
    if (!within(ARM32_HEAP_START, m->heap, addr, bytes)) return BAD_RANGE;
    for (uint32_t i = 0; i < bytes / A32_PAGE; ++i)
        if (m->kind[addr / A32_PAGE + i] != HEAP_RW) return BAD_RANGE;
    if (perm != 3) {
        uint32_t rc = protect_heap(m, addr, bytes, perm);
        if (rc) return rc;
    }
    mark(m, addr, bytes, perm == 3 ? PIN_RW : perm == 1 ? PIN_R : PIN_NONE);
    return 0;
}

uint32_t a32_mem_unpin(A32Memory *m, uint32_t addr, uint32_t bytes) {
    // Only the live handle supplies these bounds. Restore the original pages.
    if (!within(ARM32_HEAP_START, m->heap, addr, bytes) || !bytes ||
        (addr | bytes) % A32_PAGE || m->kind[addr / A32_PAGE] < PIN_NONE) return BAD_RANGE;
    if (m->kind[addr / A32_PAGE] != PIN_RW &&
        mprotect(m->window + addr, bytes, PROT_READ | PROT_WRITE)) {
        m->failed = 1;
        return NO_MEMORY;
    }
    mark(m, addr, bytes, HEAP_RW);
    return 0;
}

// Copy into a previously inaccessible range, then revoke the old range.
// Publish the move only after both host protection changes succeed.
static int transfer(A32Memory *m, uint32_t to, uint32_t from, uint32_t bytes) {
    if (mprotect(m->window + to, bytes, PROT_READ | PROT_WRITE)) return 0;
    memcpy(m->window + to, m->window + from, bytes);
    return !mprotect(m->window + from, bytes, PROT_NONE);
}

static uint32_t move_pages(A32Memory *m, uint32_t dst, uint32_t src, uint32_t size, int undo) {
    if ((dst | src) % A32_PAGE) return BAD_ADDRESS;
    if (!size || size % A32_PAGE) return BAD_SIZE;
    if (!within(ARM32_STACK_START, ARM32_STACK_SIZE, dst, size)) return BAD_DEST;
    if (!within(ARM32_HEAP_START, m->heap, src, size) ||
        (dst | src | size) % m->host_page) return BAD_RANGE;
    A32Move *slot = NULL;
    for (unsigned i = 0; i < A32_MOVES; ++i) {
        A32Move *v = &m->moves[i];
        if (undo && v->dst == dst && v->src == src && v->size == size) slot = v;
        if (!undo && !v->size) slot = v;
    }
    if (undo) {
        if (!slot || slot->in_use) return BAD_RANGE;
    } else {
        if (!a32_mem_free(m, dst, size) || !a32_mem_access(m, src, size, 1) || pinned(m, src, size)) return BAD_RANGE;
        if (!slot) return NO_RESOURCES;
    }
    if (!transfer(m, undo ? src : dst, undo ? dst : src, size)) {
        m->failed = 1;
        return NO_MEMORY;
    }
    mark(m, dst, size, undo ? FREE : MOVED);
    mark(m, src, size, undo ? HEAP_RW : BORROWED);
    *slot = undo ? (A32Move){0} : (A32Move){dst, src, size, 0};
    return 0;
}

uint32_t a32_mem_change(A32Memory *m, unsigned id, uint32_t r[4]) {
    if (id == 1) {
        uint32_t result = resize(m, r[1]);
        r[1] = result ? 0 : ARM32_HEAP_START;
        return result;
    }
    if (id == 2) return protect_heap(m, r[0], r[1], r[2]);
    return move_pages(m, r[0], r[1], r[2], id == 5);
}

void a32_mem_query(const A32Memory *m, uint32_t addr, void *out) {
    uint32_t lo = addr / A32_PAGE, hi = lo + 1;
    uint8_t k = m->kind[lo];
    while (lo && m->kind[lo - 1] == k) --lo;
    while (hi < A32_PAGES && m->kind[hi] == k) ++hi;
    // Both address fields in Horizon MemoryInfo are 64-bit even for A32.
    uint64_t size = (uint64_t)(hi - lo) * A32_PAGE;
    uint32_t info[10] = {lo * A32_PAGE, 0, (uint32_t)size, (uint32_t)(size >> 32),
                         types[k], k == BORROWED || k >= PIN_NONE, permissions[k], 0, 0, 0};
    memcpy(out, info, sizeof info);
}
