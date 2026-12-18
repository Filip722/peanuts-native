#pragma once
#include "loader.h"

// The test target accepts a narrow subset. Keep allocation limits independent
// of untrusted ELF headers. Host storage never has execute permission.
enum { MAX_MODULES = 64, MAX_SEGMENTS = 16, MAX_TOTAL = 256 << 20 };
enum { X = 1, W = 2, R = 4 };
enum {
    PLTRELSZ = 2,
    HASH = 4,
    STRTAB,
    SYMTAB,
    RELA,
    RELASZ,
    RELAENT,
    STRSZ,
    SYMENT,
    REL = 17,
    RELSZ,
    RELENT,
    PLTREL,
    JMPREL = 23
};

typedef struct {
    uint32_t va, file, bytes, mem, flags;
} Segment;

typedef struct {
    uint8_t *data;
    uint32_t base, size, nseg, tag[24], buckets, symbols;
    Segment seg[MAX_SEGMENTS], dynamic;
} Module;

struct A32Set {
    size_t count;
    Module modules[];
};

static inline uint32_t rd(const uint8_t *p) {
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static inline int fits(uint64_t size, uint32_t off, uint64_t length) {
    return off <= size && length <= size - off;
}

static inline int overlaps(uint32_t a, uint32_t n, uint32_t b, uint32_t m) {
    return n && m && a < (uint64_t)b + m && b < (uint64_t)a + n;
}

// A mapper owns only its module. The linker releases any allocation on error.
typedef const char *(*A32Map)(Module *, const A32Input *, uint32_t *budget);
const char *a32_link(const A32Input *files, size_t count, const A32Import *imports, size_t nimports,
                     A32Map map, A32Set **out);
const char *a32_tables(Module *m);

// NSO launch targets must stay in the module's A32 text, outside the header.
static inline int a32_text_entry(const Module *m, uint32_t off) {
    return !(off & 3) && off >= 8 && fits(m->seg[0].bytes, off, 4) &&
           !overlaps(off, 4, rd(m->data + 4), 28);
}
int a32_entry(const A32Set *set, size_t module, const char *name, uint32_t *guest);
