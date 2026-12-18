#include "loader.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t data[3][16384], original[3][16384];
static A32Input files[3];
static A32Import mock = {"host_adjust", 0x0800000c};
static unsigned rejected;

static uint32_t get(const uint8_t *p) {
    uint32_t x;
    memcpy(&x, p, 4);
    return x;
}

static void put(uint8_t *p, uint32_t x) { memcpy(p, &x, 4); }

static uint8_t *ph(unsigned i, uint32_t type, unsigned nth) {
    uint8_t *p = data[i] + get(data[i] + 28);
    for (unsigned j = 0; j < (get(data[i] + 44) & 65535); ++j, p += 32)
        if (get(p) == type && nth-- == 0) return p;
    assert(0);
    return NULL;
}

// These fixtures link their read-only tables into the first segment at VA 0.
static uint8_t *tag(unsigned i, uint32_t key) {
    uint8_t *h = ph(i, 2, 0), *d = data[i] + get(h + 4);
    for (unsigned j = 0; j < get(h + 16); j += 8)
        if (get(d + j) == key) return d + j + 4;
    assert(0);
    return NULL;
}

static uint8_t *table(unsigned i, unsigned key) {
    unsigned pos = get(tag(i, key));
    assert(pos < files[i].length);
    return data[i] + pos;
}

static uint32_t lookup(A32Set *s, size_t module, const char *name) {
    uint32_t addr;
    assert(a32_symbol(s, module, name, &addr));
    return addr;
}

static A32Set *load(size_t count, size_t mocks) {
    A32Set *s = NULL;
    const char *error = a32_load(files, count, &mock, mocks, &s);
    if (error) fprintf(stderr, "load failed: %s\n", error);
    assert(!error && s);
    return s;
}

static void reject(const char *expected, size_t mocks) {
    A32Set *s = (void *)data;
    const char *error = a32_load(files, 3, &mock, mocks, &s);
    if (!error || strcmp(expected, error))
        fprintf(stderr, "expected %s, got %s\n", expected, error ? error : "success");
    assert(error && !strcmp(expected, error) && !s);
    ++rejected;
    memcpy(data, original, sizeof data);
}

typedef struct { const char *want; uint32_t addr; unsigned seen, others; } Visit;
static void visit_function(void *ctx, const char *name, uint32_t guest, uint32_t size) {
    Visit *v = ctx;
    (void)size;
    if (!strcmp(name, v->want)) { ++v->seen; v->addr = guest; }
    else ++v->others;
}

static void link_test(void) {
    A32Set *s = load(3, 1);
    uint32_t n, addr;
    const uint8_t *a = a32_image(s, 0, &n);
    uint32_t ptr = lookup(s, 0, "pointers") - files[0].base;
    uint32_t factor = lookup(s, 2, "factor");
    assert(ptr + 12 <= n && get(a + ptr) == files[0].base + ptr + 8);
    assert(get(a + ptr + 4) == factor + 4 && get(a + ptr + 8) == 7);
    assert(get(a + get(table(0, 23))) == lookup(s, 1, "worker"));
    const uint8_t *b = a32_image(s, 1, &n);
    assert(get(b + get(table(1, 17))) == factor);
    assert(get(b + get(table(1, 23))) == lookup(s, 2, "service"));
    const uint8_t *c = a32_image(s, 2, &n);
    assert(get(c + get(table(2, 23))) == mock.address);
    assert(!a32_symbol(s, 3, "service", &addr) && !a32_image(s, 3, &n));
    assert(!a32_symbol(s, 0, "worker", &addr));
    // The scoping listing: exported functions with their guest addresses; data symbols are not listed.
    Visit fn = {.want = "service"}, object = {.want = "factor"};
    a32_each_function(s, 2, visit_function, &fn);
    a32_each_function(s, 2, visit_function, &object);
    assert(fn.seen == 1 && fn.addr == lookup(s, 2, "service") && !object.seen);
    a32_each_function(s, 3, visit_function, &fn);
    assert(fn.seen == 1);
    assert(!memcmp(data, original, sizeof data));
    a32_free(s);
}

static void binding_tests(void) {
    uint32_t n;
    // Two copies of the provider at different guest addresses. First wins.
    A32Input two[] = {files[2], files[2]};
    two[1].base = 0xf0000000u;
    A32Input list[] = {files[0], files[1], two[1], two[0]};
    A32Set *s = NULL;
    assert(!a32_load(list, 4, &mock, 1, &s));
    assert(get(a32_image(s, 1, &n) + get(table(1, 17))) == lookup(s, 2, "factor"));
    assert(lookup(s, 2, "factor") != lookup(s, 3, "factor"));
    a32_free(s);

    // The same unbound symbol is optional only with STB_WEAK.
    uint32_t index = get(table(2, 23) + 4) >> 8;
    table(2, 6)[16 * index + 12] = 0x20;
    s = load(3, 0);
    assert(!get(a32_image(s, 2, &n) + get(table(2, 23))));
    a32_free(s);
    memcpy(data, original, sizeof data);
}

static void errors(void) {
    size_t length = files[0].length;
    files[0].length = 51;
    reject("expected ARM ELF32 ET_DYN", 1);
    files[0].length = 52;
    reject("bad program headers", 1);
    files[0].length = length;
    data[1][4] = 2;
    reject("expected ARM ELF32 ET_DYN", 1);
    put(table(0, 17), UINT32_MAX);
    reject("bad relocation target", 1);
    table(0, 17)[4] = 255;
    reject("unsupported ARM relocation", 1);
    put(table(0, 17) + 4, 0xffffff02);
    reject("bad symbol index", 1);
    reject("unresolved required symbol", 0);
    put(ph(0, 2, 0) + 16, 8);
    reject("unterminated dynamic table", 1);
    uint32_t worker = get(table(0, 23) + 4) >> 8;
    const char *name = (char *)table(0, 5) + get(table(0, 6) + 16 * worker);
    for (uint32_t i = 1; i < get(table(1, 4) + 4); ++i) {
        uint8_t *sym = table(1, 6) + 16 * i;
        if (!strcmp(name, (char *)table(1, 5) + get(sym))) sym[14] = sym[15] = 0;
    }
    reject("unresolved required symbol", 1);
    put(table(0, 6) + 16, get(tag(0, 10)));
    reject("bad symbol name", 1);
    put(table(0, 6) + 16 + 4, 0x1000);
    reject("bad symbol value", 1);
    put(table(0, 17), get(ph(0, 2, 0) + 8));
    reject("bad relocation target", 1);
    put(tag(0, 18), 0);
    reject("bad REL ranges", 1);
    put(tag(0, 17) - 4, 0x6fffe000);
    reject("unsupported relocation table", 1);
    put(table(0, 4) + 4, UINT32_MAX);
    reject("bad hash or symbol range", 1);
    put(table(0, 4) + 8, UINT32_MAX);
    reject("bad hash chain", 1);
    put(tag(0, 18), UINT32_MAX - 7);
    reject("bad REL ranges", 1);
    put(table(0, 17), get(ph(0, 1, 1) + 8));
    reject("bad relocation target", 1);
    put(table(0, 17) + 8, get(table(0, 17)));
    reject("duplicate relocation target", 1);
    put(ph(0, 1, 1) + 24, 7);
    reject("bad load permissions or alignment", 1);
    put(ph(0, 1, 0) + 20, UINT32_MAX);
    reject("segment out of bounds", 1);
    uint32_t base = files[2].base;
    files[2].base = files[1].base;
    reject("overlapping guest images", 1);
    files[2].base = 0xfffff000u;
    reject("segment out of bounds", 1);
    files[2].base = base;
}

static void indexes(void) {
    uint32_t words[] = {0x32335241, 1, 8, 16, 0, 12};
    const uint8_t *idx = (const uint8_t *)words;
    assert(a32_index_valid(idx, 24, 8, 16));
    assert(!a32_index_valid(idx, 23, 8, 16));
    assert(!a32_index_valid(idx, 24, 8, 20));
    words[5] = 16;
    assert(!a32_index_valid(idx, 24, 8, 16));
    words[5] = 1;
    assert(!a32_index_valid(idx, 24, 8, 16));
    words[5] = 12;
    words[4] = 4;
    assert(!a32_index_valid(idx, 24, 8, 16));
    words[4] = 0;
    uint32_t descending[] = {0x32335241, 1, 12, 16, 0, 12, 8};
    assert(!a32_index_valid((const uint8_t *)descending, sizeof descending, 12, 16));
    words[1] = 2;
    assert(!a32_index_valid(idx, 24, 8, 16));
}

void test_nso(void);

int main(void) {
    test_nso();
    const char *names[] = {"main.elf", "worker.elf", "service.elf"};
    for (unsigned i = 0; i < 3; ++i) {
        FILE *f = fopen(names[i], "rb");
        assert(f);
        size_t length = fread(data[i], 1, sizeof data[i], f);
        assert(length && feof(f) && !ferror(f));
        fclose(f);
        files[i] = (A32Input){data[i], length, 0x400000 + 65536 * i};
    }
    memcpy(original, data, sizeof data);
    link_test();
#ifdef TEST_A32_TRANSLATE
    void translation_test(A32Set *);
    A32Set *set = load(3, 1);
    translation_test(set);
    a32_free(set);
#endif
    binding_tests();
    errors();
    indexes();
    link_test(); // successful reload after every failed set was discarded
    printf("PASS 3 ELF32 modules, 6 relocations, weak and duplicate providers, "
           "%u rejected sets, 7 rejected indexes, clean reload\n",
           rejected);
}
