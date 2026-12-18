// In-memory adapter for the pinned nxnative ARM instruction encoder (MIT).
// See prepare_encoder.py and LICENSE-nxnative. No files or executable mappings.
#include "translate.h"
#include "loader_internal.h"
#define DM_ARM32_IMPL
#include "arm32.h"
#include <setjmp.h>
#include <stdlib.h>

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error The v1 translation format requires a little-endian host
#endif

enum { PAGE_BYTES = 16384, MAX_CODE = 128 << 20 };
struct A32Translation {
    size_t count;
    A32Code modules[];
};

typedef struct {
    uint32_t tr_idx, guest_target;
} Branch;

typedef struct {
    uint32_t *code;
    size_t len, cap, max_words;
    Branch *fix;
    size_t nfix, fixcap;
    uint32_t text_size, cur_off, n_lowered, n_fallback;
    jmp_buf stop;
    const char *error;
} emit_t;

// The encoder has nested void emission helpers and writes back to emitted
// placeholders. Stop immediately if growth fails. All allocations live in
// the caller's state, outside the setjmp frame, for a single cleanup path.
static _Noreturn void stop(emit_t *e, const char *error) {
    e->error = error;
    longjmp(e->stop, 1);
}

static void emit(emit_t *e, uint32_t word) {
    if (e->len == e->cap) {
        if (e->len >= e->max_words) stop(e, "ARM64 code budget exceeded");
        size_t next = e->cap ? e->cap * 2 : PAGE_BYTES / 4;
        if (next > e->max_words) next = e->max_words;
        uint32_t *p = realloc(e->code, next * sizeof(*p));
        if (!p) stop(e, "ARM64 code allocation failed");
        e->code = p;
        e->cap = next;
    }
    e->code[e->len++] = word;
}

static void add_fixup(emit_t *e, uint32_t tr_idx, uint32_t guest_target) {
    if (e->nfix == e->fixcap) {
        size_t next = e->fixcap ? e->fixcap * 2 : 256;
        if (next > e->text_size / 4) next = e->text_size / 4;
        if (next <= e->nfix) stop(e, "too many ARM branch fixups");
        Branch *p = realloc(e->fix, next * sizeof(*p));
        if (!p) stop(e, "ARM branch allocation failed");
        e->fix = p;
        e->fixcap = next;
    }
    e->fix[e->nfix++] = (Branch){tr_idx, guest_target};
}

#include "a32_encoder.inc"

static const char *encode(emit_t *e, const uint8_t *image, uint32_t start, uint32_t *offsets) {
    if (setjmp(e->stop)) return e->error;
    for (uint32_t off = 0; off < e->text_size; off += 4) {
        e->cur_off = off;
        offsets[off / 4] = (uint32_t)(4 * e->len);
        // ELF fixtures have nonzero text VAs. Preserve PC-relative offsets
        // without decoding their ELF headers or read-only tables.
        translate_insn(e, off < start ? 0xe320f000u : rd(image + off));
    }
    for (size_t i = 0; i < e->nfix; ++i) {
        Branch b = e->fix[i];
        if (b.tr_idx >= e->len || b.guest_target % 4 || b.guest_target < start ||
            b.guest_target >= e->text_size)
            return "invalid ARM branch fixup";
        int64_t delta = (int64_t)(offsets[b.guest_target / 4] / 4) - b.tr_idx;
        if (delta < -(1 << 25) || delta >= (1 << 25)) return "ARM64 branch out of range";
        e->code[b.tr_idx] = (e->code[b.tr_idx] & 0xfc000000u) | ((uint32_t)delta & 0x03ffffffu); // b or bl
    }
    while (e->len % (PAGE_BYTES / 4)) emit(e, a64_nop());
    return NULL;
}

static const char *translate_module(const Module *m, size_t *remaining, A32Code *out) {
    const Segment *text = NULL;
    for (uint32_t i = 0; i < m->nseg; ++i) {
        if (!(m->seg[i].flags & X)) continue;
        if (text) return "multiple ARM text segments";
        text = &m->seg[i];
    }
    if (!text || !text->bytes || text->va % 4 || text->bytes % 4 || text->bytes != text->mem)
        return "expected word-aligned ARM text";
    if (m->base % 65536 || m->base < ARM32_MOD_START || (uint64_t)m->base + m->size > ARM32_MOD_END)
        return "module outside ARM32 dispatch layout";

    uint32_t size = text->va + text->bytes;
    size_t index_bytes = 16u + size;
    if (*remaining < index_bytes + PAGE_BYTES) return "translation output budget exceeded";
    size_t available = *remaining - index_bytes;
    emit_t e = {.max_words = (available < MAX_CODE ? available : MAX_CODE) / 4, .text_size = size};
    uint32_t *index = malloc(index_bytes);
    if (!index) return "translation index allocation failed";
    const char *error = encode(&e, m->data, text->va, index + 4);
    free(e.fix);
    if (!error) {
        uint32_t bytes = (uint32_t)e.len * 4;
        index[0] = ARM32_TR_MAGIC;
        index[1] = ARM32_TR_VERSION;
        index[2] = size;
        index[3] = bytes;
        if (e.n_lowered + e.n_fallback != size / 4 ||
            !a32_index_valid((const uint8_t *)index, index_bytes, size, bytes))
            error = "invalid translation output";
        else {
            *out = (A32Code){m->base, text->va, size, bytes, e.n_lowered, e.n_fallback, e.code, index};
            *remaining -= index_bytes + bytes;
            return NULL;
        }
    }
    free(index);
    free(e.code);
    return error;
}

void a32_translation_free(A32Translation *t) {
    if (!t) return;
    for (size_t i = 0; i < t->count; ++i) {
        free((void *)t->modules[i].index);
        free((void *)t->modules[i].code);
    }
    free(t);
}

const A32Code *a32_code(const A32Translation *t, size_t module) {
    return t && module < t->count ? &t->modules[module] : NULL;
}

const char *a32_translate(const A32Set *set, size_t limit, A32Translation **out) {
    if (!out) return "missing translation output";
    *out = NULL;
    if (!set || !set->count || set->count > MAX_MODULES) return "invalid module set";
    A32Translation *t = calloc(1, sizeof(*t) + set->count * sizeof(A32Code));
    if (!t) return "translation allocation failed";
    t->count = set->count;
    for (size_t i = 0; i < t->count; ++i) {
        const char *error = translate_module(&set->modules[i], &limit, &t->modules[i]);
        if (error) {
            a32_translation_free(t);
            return error;
        }
    }
    *out = t;
    return NULL;
}
