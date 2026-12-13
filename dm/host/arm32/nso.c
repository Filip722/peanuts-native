// Standalone NSO0 v0 front end. Reuse the importer's LZ4 block and SHA-256 code.
#include "loader_internal.h"
#include "../../peanuts/import/nx_internal.h"
#include <stdlib.h>
#include <string.h>

// The MOD0 offsets are signed and relative to MOD0 itself. Compute in a
// wider type before using the offsets to form pointers into the mapped data.
static int64_t relative(const uint8_t *p, uint32_t origin) {
    uint32_t u = rd(p);
    return (int64_t)origin + u - ((u >> 31) ? (1LL << 32) : 0);
}

static const char *mod0(Module *m, const uint8_t *header) {
    const Segment *text = &m->seg[0], *ro = &m->seg[1], *data = &m->seg[2];
    uint32_t mod = rd(m->data + 4);
    if (mod < 8 || mod % 4 || !fits(text->bytes, mod, 28) || memcmp(m->data + mod, "MOD0", 4))
        return "bad MOD0 header";
    const uint8_t *p = m->data + mod;
    int64_t va = relative(p + 4, mod);
    int64_t bss = relative(p + 8, mod), end = relative(p + 12, mod);
    uint32_t file_end = data->va + data->bytes;
    if (bss < file_end || end < bss || end > data->va + data->mem) return "bad MOD0 BSS";
    if (va < data->va || va % 4 || va + 8 > file_end) return "bad MOD0 dynamic address";

    // MOD0 has no PT_DYNAMIC size. Stop at the first DT_NULL within initialized
    // data, so the GOT following it remains a valid relocation destination.
    uint32_t start = (uint32_t)va, cursor = start;
    while (fits(file_end, cursor, 8) && rd(m->data + cursor)) cursor += 8;
    if (!fits(file_end, cursor, 8)) return "unterminated MOD0 dynamic table";
    uint32_t bytes = cursor + 8 - start;
    m->dynamic = (Segment){start, start, bytes, bytes, R};
    const char *error = a32_tables(m);
    if (error) return error;

    // NSO points to dynstr and dynsym relative to rodata. Require the NSO
    // and ELF descriptions of the tables to agree in this supported subset.
    const uint32_t offsets[] = {m->tag[STRTAB], m->tag[SYMTAB]};
    const uint32_t lengths[] = {m->tag[STRSZ], m->symbols * 16};
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t off = rd(header + 0x90 + 8 * i), length = rd(header + 0x94 + 8 * i);
        if (!fits(ro->bytes, off, length) || ro->va + off != offsets[i] || length != lengths[i])
            return "NSO and dynamic tables disagree";
    }
    return NULL;
}

static const char *map_nso(Module *m, const A32Input *in, uint32_t *budget) {
    const uint8_t *f = in->file;
    if (!f || in->length < 0x100 || memcmp(f, "NSO0", 4) || rd(f + 4)) return "expected NSO0 v0";
    uint32_t flags = rd(f + 12);
    if (flags & ~0x3fu) return "unsupported NSO flags";
    if (in->base % 4096) return "unaligned NSO base";
    m->base = in->base;
    const unsigned access[] = {R | X, R, R | W};
    uint32_t stored[3], next_va = 0;
    uint64_t next_file = 0x100;
    for (unsigned i = 0; i < 3; ++i) {
        const uint8_t *p = f + 0x10 + 16 * i;
        uint32_t off = rd(p), va = rd(p + 4), bytes = rd(p + 8);
        stored[i] = (flags & (1u << i)) ? rd(f + 0x60 + 4 * i) : bytes;
        if (!bytes || !stored[i] || off < next_file || !fits(in->length, off, stored[i]))
            return "bad NSO file range";
        if ((!i && (va || bytes < 8)) || va % 4096 || va < next_va || !fits(*budget, va, bytes))
            return "bad NSO memory range";
        // After decoding, file-backed data is addressed in the expanded image.
        m->seg[i] = (Segment){va, va, bytes, bytes, access[i]};
        next_va = va + bytes;
        next_file = (uint64_t)off + stored[i];
    }
    m->nseg = 3;
    uint32_t bss = rd(f + 0x3c);
    // Match the translator's 16 KiB image extent. Padding is not writable BSS.
    uint64_t size = ((uint64_t)next_va + bss + 16383) & ~16383ull;
    if (size > *budget || in->base + size > (1ull << 32)) return "NSO image too large";
    m->seg[2].mem += bss;
    m->size = (uint32_t)size;
    *budget -= m->size;
    m->data = calloc(1, m->size);
    if (!m->data) return "image allocation failed";
    for (unsigned i = 0; i < 3; ++i) {
        const Segment *s = &m->seg[i];
        const uint8_t *src = f + rd(f + 0x10 + 16 * i);
        uint8_t *dst = m->data + s->va;
        if (flags & (1u << i)) {
            if (nx_lz4_decompress(src, stored[i], dst, s->bytes) != (long)s->bytes)
                return "invalid NSO LZ4 block";
        } else {
            memcpy(dst, src, s->bytes);
        }
        if (flags & (8u << i)) {
            uint8_t hash[32];
            nx_sha256(dst, s->bytes, hash);
            if (memcmp(hash, f + 0xa0 + 32 * i, 32)) return "NSO segment hash mismatch";
        }
    }
    return mod0(m, f);
}

const char *a32_load_nso(const A32Input *files, size_t count, const uint8_t *npdm, size_t npdm_length,
                         const A32Import *imports, size_t nimports, A32Set **out) {
    if (!out) return "missing output";
    *out = NULL;
    // META bit 0 selects instruction width. Bits 1..3 must describe a 32-bit address space.
    if (!npdm || npdm_length < 0x80 || memcmp(npdm, "META", 4) || (npdm[12] & 0x0b))
        return "expected 32-bit NPDM";
    return a32_link(files, count, imports, nimports, map_nso, out);
}
