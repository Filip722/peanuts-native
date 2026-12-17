#include "loader_internal.h"
#include <stdlib.h>
#include <string.h>

enum { ABS32 = 2, GLOB_DAT = 21, JUMP_SLOT, RELATIVE };

// Metadata must be file-backed. Relocation destinations may be in BSS.
static const Segment *region(const Module *m, uint32_t va, uint64_t size, int access) {
    for (unsigned i = 0; i < m->nseg; ++i) {
        const Segment *s = &m->seg[i];
        if (va >= s->va && (access != W || (s->flags & W)) &&
            fits(access == 0 ? s->bytes : s->mem, va - s->va, size))
            return s;
    }
    return NULL;
}

static const uint8_t *symbol(const Module *m, uint32_t i) { return m->data + m->tag[SYMTAB] + 16 * i; }

static const char *name_of(const Module *m, const uint8_t *sym) {
    return (const char *)m->data + m->tag[STRTAB] + rd(sym);
}

static uint32_t sysv_hash(const char *name) {
    uint32_t h = 0;
    while (*name) {
        h = (h << 4) + (unsigned char)*name++;
        uint32_t top = h & 0xf0000000u;
        h = (h ^ (top >> 24)) & ~top;
    }
    return h;
}

const char *a32_tables(Module *m) {
    Segment dyn = m->dynamic;
    uint32_t *t = m->tag;
    const Segment *s = region(m, dyn.va, dyn.bytes, 0);
    if (!s || dyn.file != (uint64_t)s->file + (dyn.va - s->va) || dyn.bytes % 8) return "bad dynamic range";
    uint32_t seen = 0, off = 0;
    for (; off < dyn.bytes; off += 8) {
        const uint8_t *d = m->data + dyn.va + off;
        uint32_t k = rd(d);
        if (!k) break;
        if (k == RELA || k == RELASZ || k == RELAENT || k == 22 || (k >= 35 && k <= 37) ||
            (k >= 0x6fffe000 && k <= 0x6fffe005) || (k >= 0x6000000f && k <= 0x60000012))
            return "unsupported relocation table";
        if (k >= 24 || k == 1) continue;
        if (seen & (1u << k)) return "duplicate dynamic tag";
        seen |= 1u << k;
        t[k] = rd(d + 4);
    }
    if (off == dyn.bytes) return "unterminated dynamic table";
    if (!t[HASH] || !t[STRTAB] || !t[SYMTAB] || !t[STRSZ] || t[SYMENT] != 16 || !region(m, t[HASH], 8, 0) ||
        !region(m, t[STRTAB], t[STRSZ], 0) || m->data[t[STRTAB]] || m->data[t[STRTAB] + t[STRSZ] - 1])
        return "bad dynamic tables";
    if (!!t[REL] != !!t[RELSZ] || !!t[JMPREL] != !!t[PLTRELSZ] ||
        (t[RELSZ] && (!t[REL] || t[RELENT] != 8 || t[RELSZ] % 8 || !region(m, t[REL], t[RELSZ], 0))) ||
        (t[PLTRELSZ] &&
         (!t[JMPREL] || t[PLTREL] != REL || t[PLTRELSZ] % 8 || !region(m, t[JMPREL], t[PLTRELSZ], 0))) ||
        overlaps(t[REL], t[RELSZ], t[JMPREL], t[PLTRELSZ]))
        return "bad REL ranges";

    const uint8_t *h = m->data + t[HASH];
    m->buckets = rd(h);
    m->symbols = rd(h + 4);
    uint64_t hash_bytes = 4 * (2ull + m->buckets + m->symbols);
    if (!m->buckets || !m->symbols || !region(m, t[HASH], hash_bytes, 0) ||
        !region(m, t[SYMTAB], 16ull * m->symbols, 0))
        return "bad hash or symbol range";
    // No relocation can invalidate these tables while the linker is using them.
    for (unsigned i = 0; i < m->nseg; ++i) {
        const Segment *p = &m->seg[i];
        if (!(p->flags & W)) continue;
        if (overlaps(p->va, p->mem, t[HASH], hash_bytes) || overlaps(p->va, p->mem, t[STRTAB], t[STRSZ]) ||
            overlaps(p->va, p->mem, t[SYMTAB], 16 * m->symbols) ||
            overlaps(p->va, p->mem, t[REL], t[RELSZ]) || overlaps(p->va, p->mem, t[JMPREL], t[PLTRELSZ]))
            return "writable linker metadata";
    }
    for (uint32_t i = 0; i < m->symbols; ++i) {
        const uint8_t *sym = symbol(m, i);
        unsigned section = sym[14] | (unsigned)sym[15] << 8;
        if (rd(sym) >= t[STRSZ]) return "bad symbol name";
        // SDK 4 also emits zero-sized global linker labels with SHN_ABS.
        // Keep the image bounds below and never treat them as callable entries.
        int absolute_label = section == 0xfff1 && sym[12] == 0x10 && !rd(sym + 8);
        if ((sym[12] >> 4) > 2 || (sym[12] & 15) > 2 || (section >= 0xff00 && !absolute_label))
            return "unsupported symbol";
        // A zero-sized STT_NOTYPE linker label can name the first address after BSS.
        // This grants no extra byte to reads or relocations.
        uint32_t value = rd(sym + 4), size = rd(sym + 8);
        if (section && !region(m, value, size ? size : 1, R)) {
            const Segment *last = &m->seg[m->nseg - 1];
            if (size || (sym[12] & 15) || !(last->flags & W) || value != last->va + last->mem ||
                (uint64_t)m->base + value > UINT32_MAX)
                return "bad symbol value";
        }
    }
    uint32_t steps = 0;
    for (uint32_t b = 0; b < m->buckets; ++b) {
        uint32_t i = rd(h + 8 + 4 * b);
        while (i) {
            if (i >= m->symbols || ++steps >= m->symbols ||
                sysv_hash(name_of(m, symbol(m, i))) % m->buckets != b)
                return "bad hash chain";
            i = rd(h + 8 + 4 * (m->buckets + i));
        }
    }
    return NULL;
}

static const char *map_elf(Module *m, const A32Input *in, uint32_t *budget) {
    const uint8_t *f = in->file;
    if (!f || in->length < 52 || memcmp(f, "\177ELF\1\1\1", 7) || rd(f + 16) != 0x00280003 ||
        rd(f + 20) != 1 || rd(f + 40) != 0x00200034)
        return "expected ARM ELF32 ET_DYN";
    uint32_t ph = rd(f + 28), n = rd(f + 44) & 0xffff;
    if (!fits(in->length, ph, 32ull * n)) return "bad program headers";

    m->base = in->base;
    for (uint32_t i = 0; i < n; ++i) {
        const uint8_t *p = f + ph + 32 * i;
        uint32_t type = rd(p), align = rd(p + 28);
        if (type == 3 || type == 7) return "interpreter or TLS unsupported";
        if (type != 1 && type != 2) continue;
        Segment s = {rd(p + 8), rd(p + 4), rd(p + 16), rd(p + 20), rd(p + 24)};
        if (s.bytes > s.mem || !fits(in->length, s.file, s.bytes) || !fits(*budget, s.va, s.mem) ||
            (uint64_t)m->base + s.va + s.mem > (1ull << 32))
            return "segment out of bounds";
        if (type == 2) {
            if (m->dynamic.bytes || !s.bytes) return "bad dynamic segment";
            m->dynamic = s;
            continue;
        }
        if (!s.mem) continue;
        if (!(s.flags & R) || ((s.flags & W) && (s.flags & X)) ||
            (align > 1 && ((align & (align - 1)) || ((m->base + s.va - s.file) & (align - 1)))))
            return "bad load permissions or alignment";
        if (m->nseg == MAX_SEGMENTS) return "too many segments";
        for (unsigned j = 0; j < m->nseg; ++j)
            if (overlaps(s.va, s.mem, m->seg[j].va, m->seg[j].mem)) return "overlapping segments";
        m->seg[m->nseg++] = s;
        if (s.va + s.mem > m->size) m->size = s.va + s.mem;
    }
    if (!m->size || !m->dynamic.bytes) return "missing load or dynamic segment";
    *budget -= m->size;
    m->data = calloc(1, m->size);
    if (!m->data) return "image allocation failed";
    for (unsigned i = 0; i < m->nseg; ++i) {
        const Segment *s = &m->seg[i];
        memcpy(m->data + s->va, f + s->file, s->bytes);
    }
    return a32_tables(m);
}

static uint32_t symbol_value(const Module *m, const uint8_t *s) {
    return (s[14] == 0xf1 && s[15] == 0xff ? 0 : m->base) + rd(s + 4);
}

static int find_symbol(const A32Set *set, size_t module, const char *name, uint32_t *guest, int entry) {
    if (!set || module >= set->count || !name || !*name || !guest) return 0;
    const Module *m = &set->modules[module];
    const uint8_t *b = m->data + m->tag[HASH] + 8;
    uint32_t i = rd(b + 4 * (sysv_hash(name) % m->buckets));
    while (i) {
        const uint8_t *s = symbol(m, i);
        unsigned vis = s[13] & 3;
        if ((s[14] || s[15]) && (s[12] >> 4) && (vis == 0 || vis == 3) && !strcmp(name, name_of(m, s))) {
            if (entry && ((s[12] & 15) != 2 || !a32_text_entry(m, rd(s + 4)))) return 0;
            *guest = symbol_value(m, s);
            return 1;
        }
        i = rd(b + 4 * (m->buckets + i));
    }
    return 0;
}

void a32_each_function(const A32Set *set, size_t module,
                       void (*visit)(void *ctx, const char *name, uint32_t guest, uint32_t size), void *ctx) {
    if (!set || module >= set->count || !visit) return;
    const Module *m = &set->modules[module];
    for (uint32_t i = 1; i < m->symbols; ++i) {
        const uint8_t *s = symbol(m, i);
        if ((s[12] & 15) != 2 || !(s[14] || s[15]) || !(s[12] >> 4)) continue; // defined global or weak functions
        visit(ctx, name_of(m, s), m->base + rd(s + 4), rd(s + 8));
    }
}

int a32_symbol(const A32Set *set, size_t module, const char *name, uint32_t *guest) {
    return find_symbol(set, module, name, guest, 0);
}

int a32_entry(const A32Set *set, size_t module, const char *name, uint32_t *guest) {
    return find_symbol(set, module, name, guest, 1);
}

static int resolve(const A32Set *set, const Module *m, const uint8_t *s, const A32Import *imports,
                   size_t nimports, uint32_t *value) {
    unsigned bind = s[12] >> 4, vis = s[13] & 3;
    const char *name = name_of(m, s);
    if (bind && !vis) {
        for (size_t j = 0; j < set->count; ++j)
            if (a32_symbol(set, j, name, value)) return 1;
    }
    if (s[14] || s[15]) {
        *value = symbol_value(m, s);
        return 1;
    }
    if (!bind || vis || !*name) return 0;
    for (size_t j = 0; j < nimports; ++j) {
        if (imports[j].name && !strcmp(name, imports[j].name)) {
            *value = imports[j].address;
            return 1;
        }
    }
    *value = 0;
    return bind == 2;
}

static const char *relocate(const A32Set *set, Module *m, const A32Import *imports, size_t nimports,
                            uint8_t *used) {
    for (unsigned plt = 0; plt < 2; ++plt) {
        uint32_t bytes = m->tag[plt ? PLTRELSZ : RELSZ];
        uint32_t table = m->tag[plt ? JMPREL : REL];
        for (uint32_t off = 0; off < bytes; off += 8) {
            const uint8_t *r = m->data + table + off;
            uint32_t dst = rd(r), info = rd(r + 4), index = info >> 8, kind = info & 255;
            if (dst % 4 || !region(m, dst, 4, W) || overlaps(dst, 4, m->dynamic.va, m->dynamic.bytes))
                return "bad relocation target";
            uint8_t mask = 1u << ((dst / 4) % 8);
            if (used[dst / 32] & mask) return "duplicate relocation target";
            used[dst / 32] |= mask;
            if (index >= m->symbols) return "bad symbol index";
            uint32_t value = m->base;
            if (kind == RELATIVE) {
                if (index) return "symbol on RELATIVE";
            } else {
                if (kind != ABS32 && kind != GLOB_DAT && kind != JUMP_SLOT)
                    return "unsupported ARM relocation";
                if (!resolve(set, m, symbol(m, index), imports, nimports, &value))
                    return "unresolved required symbol";
            }
            // REL addends use 32-bit guest arithmetic, including negative addends.
            uint8_t *p = m->data + dst;
            if (kind == ABS32 || kind == RELATIVE) value += rd(p);
            for (unsigned j = 0; j < 4; ++j) p[j] = (uint8_t)(value >> (8 * j));
        }
    }
    return NULL;
}

void a32_free(A32Set *set) {
    if (!set) return;
    for (size_t i = 0; i < set->count; ++i) free(set->modules[i].data);
    free(set);
}

const uint8_t *a32_image(const A32Set *set, size_t module, uint32_t *size) {
    if (!set || !size || module >= set->count) return NULL;
    *size = set->modules[module].size;
    return set->modules[module].data;
}

const char *a32_load(const A32Input *files, size_t count, const A32Import *imports, size_t nimports,
                     A32Set **out) {
    return a32_link(files, count, imports, nimports, map_elf, out);
}

const char *a32_link(const A32Input *files, size_t count, const A32Import *imports, size_t nimports,
                     A32Map map, A32Set **out) {
    if (!out) return "missing output";
    *out = NULL;
    if (!count || count > MAX_MODULES || !files || (nimports && !imports)) return "invalid input list";
    A32Set *set = calloc(1, sizeof(*set) + count * sizeof(Module));
    if (!set) return "module allocation failed";
    set->count = count;
    uint32_t budget = MAX_TOTAL;
    const char *error = NULL;
    for (size_t i = 0; i < count; ++i) {
        Module *m = &set->modules[i];
        error = map(m, &files[i], &budget);
        if (error) goto fail;
        for (size_t j = 0; j < i; ++j) {
            Module *other = &set->modules[j];
            if (overlaps(m->base, m->size, other->base, other->size)) {
                error = "overlapping guest images";
                goto fail;
            }
        }
    }
    for (size_t i = 0; i < count; ++i) {
        Module *m = &set->modules[i];
        // One bit per four-byte word. map() rejects empty images.
        size_t bitmap_bytes = 1 + (m->size - 1) / 32;
        uint8_t *used = calloc(bitmap_bytes, 1);
        if (!used) {
            error = "relocation allocation failed";
            goto fail;
        }
        error = relocate(set, m, imports, nimports, used);
        free(used);
        if (error) goto fail;
    }
    *out = set;
    return NULL;
fail:
    a32_free(set);
    return error;
}

// Version 1 translation index: four header words then one ARM64 byte offset
// per four-byte guest instruction. This checks the layout, not code identity.
int a32_index_valid(const uint8_t *index, size_t length, uint32_t text_size, uint32_t code_size) {
    if (!index || !text_size || text_size % 4 || !code_size || code_size % 4 || length != 16ull + text_size ||
        rd(index) != 0x32335241 || rd(index + 4) != 1 || rd(index + 8) != text_size ||
        rd(index + 12) != code_size)
        return 0;
    uint32_t previous = 0;
    for (size_t off = 16; off < length; off += 4) {
        uint32_t value = rd(index + off);
        if (value % 4 || value >= code_size || value < previous || (off == 16 && value)) return 0;
        previous = value;
    }
    return 1;
}
