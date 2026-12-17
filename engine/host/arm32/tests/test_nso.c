#include "loader.h"
#ifdef TEST_A32_TRANSLATE
#include "translate.h"
#endif
#include "../../../peanuts/import/nx_crypto.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

// Two original NSO0 images. The consumer imports "flag" from the provider.
// Both use a literal-only LZ4 text block, raw rodata and raw data with BSS.
enum { TEXT = 0x100, MOD = TEXT + 2 + 8, RO = TEXT + 2 + 40, DATA = RO + 96, LENGTH = DATA + 96 };
enum { G_RO = 0x1000, G_DATA = 0x2000, DYN = DATA + 8, END = G_DATA + 128 };
static uint8_t buf[2][LENGTH], npdm[128];
static A32Input files[2];
static int rejected;

static void put(uint8_t *p, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

static uint32_t get(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static void reset(void) {
    memset(buf, 0, sizeof buf);
    memcpy(npdm, "META", 4);
    npdm[12] = 4;
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t *f = buf[i];
        files[i] = (A32Input){f, LENGTH, 0x400000 + i * 65536};
        memcpy(f, "NSO0", 4);
        put(f + 12, 1);
        const uint32_t seg[] = {TEXT, 0, 40, 0, RO, G_RO, 96, 0, DATA, G_DATA, 96, 32};
        for (unsigned k = 0; k < 12; ++k) put(f + 16 + 4 * k, seg[k]);
        put(f + 0x60, 42);
        put(f + 0x64, 96);
        put(f + 0x68, 96);
        put(f + 0x90, 48);
        put(f + 0x94, 6);
        put(f + 0x98, 16);
        put(f + 0x9c, 32);
        f[TEXT] = 0xf0;
        f[TEXT + 1] = 25;
        put(f + TEXT + 2 + 4, 8);
        memcpy(f + MOD, "MOD0", 4);
        put(f + MOD + 4, G_DATA); // VA of MOD0 plus G_DATA points eight bytes into data.
        put(f + MOD + 8, G_DATA + 96 - 8);
        put(f + MOD + 12, END - 8);
        uint8_t *r = f + RO;
        put(r, 1);
        put(r + 4, 2);
        put(r + 8, 1); // one bucket, two symbols
        put(r + 32, 1);
        r[44] = 0x10;
        if (i) {
            put(r + 36, G_DATA);
            r[46] = 1;
        }
        memcpy(r + 48, "\0flag", 6);
        put(r + 56, G_DATA);
        put(r + 60, 0x102); // ABS32
        put(r + 64, END - 4);
        put(r + 68, 23); // RELATIVE into last BSS word
        put(f + DATA, 4);
        const uint32_t tags[] = {4,  G_RO, 5,         G_RO + 48, 6,  G_RO + 16, 10, 6, 11,
                                 16, 17,   G_RO + 56, 18,        16, 19,        8,  0, 0};
        for (unsigned k = 0; k < sizeof tags / sizeof tags[0]; ++k) put(f + DYN + 4 * k, tags[k]);
    }
}

static void reject(const char *why) {
    A32Set *s = (void *)buf;
    const char *err = a32_load_nso(files, 2, npdm, sizeof npdm, NULL, 0, &s);
    if (!err || strcmp(err, why)) fprintf(stderr, "expected %s, got %s\n", why, err ? err : "success");
    assert(!s && err && !strcmp(err, why));
    ++rejected;
    reset();
}

static void verify(uint32_t address) {
    A32Set *s = NULL;
    assert(!a32_load_nso(files, 2, npdm, sizeof npdm, NULL, 0, &s));
    uint32_t size;
    const uint8_t *p = a32_image(s, 0, &size);
    assert(size == 16384 && get(p + G_DATA) == address + 4);
    assert(!get(p + END - 8) && get(p + END - 4) == files[0].base && !get(p + END));
    assert(get(buf[0] + DATA) == 4);
#ifdef TEST_A32_TRANSLATE
    A32Translation *t = NULL;
    assert(!a32_translate(s, 65536, &t));
    for (unsigned i = 0; i < 2; ++i) {
        const A32Code *c = a32_code(t, i);
        assert(c && c->guest_base == files[i].base && !c->text_start && c->text_size == 40);
        assert(c->lowered + c->fallback == 10 && c->code_size == 16384);
    }
    a32_translation_free(t);
#endif
    a32_free(s);
}

void test_nso(void) {
    reset();
    uint8_t *f = buf[1];
    put(f + 12, 0x39);
    nx_sha256(f + TEXT + 2, 40, f + 0xa0);
    nx_sha256(f + RO, 96, f + 0xc0);
    nx_sha256(f + DATA, 96, f + 0xe0);
    verify(files[1].base + G_DATA);
    f[DATA] ^= 1;
    reject("NSO segment hash mismatch");
    npdm[12] = 5;
    reject("expected 32-bit NPDM");
    npdm[12] = 6;
    reject("expected 32-bit NPDM");
    npdm[0] = 0;
    reject("expected 32-bit NPDM");
    files[1].length = 255;
    reject("expected NSO0 v0");
    memcpy(f, "\177ELF", 4);
    reject("expected NSO0 v0");
    put(f + 4, 1);
    reject("expected NSO0 v0");
    put(f + 12, 64);
    reject("unsupported NSO flags");
    files[1].base++;
    reject("unaligned NSO base");
    files[1].base = 0xfffff000u;
    reject("NSO image too large");
    put(f + 0x3c, UINT32_MAX);
    reject("NSO image too large");
    put(f + 0x60, UINT32_MAX);
    reject("bad NSO file range");
    put(f + 0x20, RO - 1);
    reject("bad NSO file range");
    --files[1].length;
    reject("bad NSO file range");
    put(f + 0x34, G_RO);
    reject("bad NSO memory range");
    put(f + 0x18, 4);
    reject("bad NSO memory range");
    f[TEXT + 1] = 24;
    reject("invalid NSO LZ4 block");
    put(f + TEXT + 6, UINT32_MAX);
    reject("bad MOD0 header");
    f[MOD] = 0;
    reject("bad MOD0 header");
    put(f + MOD + 4, 0x80000000);
    reject("bad MOD0 dynamic address");
    put(f + MOD + 4, END - 8);
    reject("bad MOD0 dynamic address");
    put(f + MOD + 8, 0);
    reject("bad MOD0 BSS");
    put(f + MOD + 12, END);
    reject("bad MOD0 BSS");
    memset(f + DYN + 64, 1, LENGTH - DYN - 64);
    reject("unterminated MOD0 dynamic table");
    put(f + 0x90, 49);
    reject("NSO and dynamic tables disagree");
    put(f + 0x9c, 16);
    reject("NSO and dynamic tables disagree");
    put(f + RO + 64, END);
    reject("bad relocation target");
    put(f + RO + 64, G_DATA + 8);
    reject("bad relocation target");
    put(f + RO + 36, END);
    verify(files[1].base + END); // one-past-end symbol with no size is a label
    f[RO + 46] = 0xf1;
    f[RO + 47] = 0xff;
    verify(END); // SHN_ABS keeps the label value without adding the load base.
    put(f + RO + 40, 1);
    reject("unsupported symbol");
    put(f + RO + 36, END);
    put(f + RO + 40, 1);
    reject("bad symbol value");
    put(f + RO + 36, END + 1);
    reject("bad symbol value");
    verify(files[1].base + G_DATA);
    printf("PASS NSO0/MOD0 linking, BSS, hashes, %d rejected sets, clean reload\n", rejected);
}
