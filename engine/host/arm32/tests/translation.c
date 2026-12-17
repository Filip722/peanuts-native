#include "translate.h"
#include "loader_internal.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void reject(const A32Set *s, size_t limit, const char *expected) {
    A32Translation *t = (void *)s;
    const char *err = a32_translate(s, limit, &t);
    if (!err || strcmp(err, expected))
        fprintf(stderr, "expected %s, got %s\n", expected, err ? err : "success");
    assert(!t && err && !strcmp(err, expected));
}

// Unit-level branch, bounds and failure tests, independent of the NDK linker.
static void encodings(void) {
    A32Set *s = calloc(1, sizeof(*s) + sizeof(Module));
    assert(s);
    s->count = 1;
    Module *m = &s->modules[0];
    m->nseg = 1;
    m->size = 16384;
    m->data = calloc(1, m->size);
    assert(m->data);
    uint32_t *words = (uint32_t *)m->data;
    words[0] = 0xea000000; // B +8
    words[1] = 0xe320f000; // NOP
    words[2] = 0xeafffffc; // B -8
    words[3] = 0xffffffff; // unsupported encoding, never executed
    Segment *x = &m->seg[0];
    *x = (Segment){0, 0, 16, 16, R | X};
    m->base = 0x401000;
    reject(s, 65536, "module outside ARM32 dispatch layout");
    m->base = 0x400000;
    x->bytes = 15;
    reject(s, 65536, "expected word-aligned ARM text");
    x->bytes = 16;
    x->flags = R;
    reject(s, 65536, "expected word-aligned ARM text");
    x->flags = R | X;
    m->nseg = 2;
    m->seg[1] = *x;
    reject(s, 65536, "multiple ARM text segments");
    m->nseg = 1;
    A32Translation *t = NULL;
    assert(!a32_translate(s, 65536, &t));
    const A32Code *c = a32_code(t, 0);
    assert(c && c->lowered == 3 && c->fallback == 1);
    uint32_t target = c->index[6] / 4;
    assert(c->code[0] == (0x14000000u | target));
    assert(c->code[target] == (0x14000000u | ((0u - target) & 0x03ffffffu)));
    a32_translation_free(t);

    x->va = 8;
    x->bytes = x->mem = 8;
    reject(s, 65536, "invalid ARM branch fixup");
    x->va = 0;
    x->bytes = x->mem = m->size;
    for (unsigned i = 0; i < m->size / 4; ++i) words[i] = 0xffffffff;
    reject(s, 16 + m->size + 16384, "ARM64 code budget exceeded");
    assert(!a32_translate(s, 1 << 20, &t));
    a32_free(s);
    assert(a32_code(t, 0)->fallback == 4096);
    a32_translation_free(t);
}

void translation_test(A32Set *s) {
    encodings();
    reject(NULL, 0, "invalid module set");
    assert(a32_translate(s, 0, NULL));
    A32Translation *t = NULL;
    assert(!a32_translate(s, 1 << 20, &t));
    assert(!a32_code(t, 3));
    size_t total = 0;
    for (unsigned i = 0; i < 3; ++i) {
        const A32Code *c = a32_code(t, i);
        assert(c && c->guest_base == 0x400000 + i * 65536);
        assert(c->text_start && c->text_start < c->text_size);
        assert(c->lowered + c->fallback == c->text_size / 4);
        assert(c->code_size && c->code_size % 16384 == 0);
        total += c->code_size + 16 + c->text_size;
    }
    // Fail on the last module. No partial translation must be published.
    reject(s, total - 1, "translation output budget exceeded");
    A32Translation *repeat = NULL;
    assert(!a32_translate(s, total, &repeat));
    for (unsigned i = 0; i < 3; ++i) {
        const A32Code *a = a32_code(t, i), *b = a32_code(repeat, i);
        assert(a->code_size == b->code_size && a->text_size == b->text_size);
        assert(!memcmp(a->code, b->code, a->code_size));
        assert(!memcmp(a->index, b->index, 16 + a->text_size));
#ifndef TEST_A32_EXECUTE
        // Only synthetic ELF inputs reach this export in the private test directory.
        char name[] = "guest0.code";
        name[5] += i;
        FILE *file = fopen(name, "wb");
        assert(file && fwrite(a->code, 1, a->code_size, file) == a->code_size);
        assert(!fclose(file));
#endif
    }
    a32_translation_free(repeat);
#ifdef TEST_A32_EXECUTE
    void execute_test(const A32Set *, const A32Translation *);
    execute_test(s, t);
#endif
    a32_translation_free(t);
    puts("PASS translation, branch fixups, fallback accounting, output limits and deterministic retry");
}
