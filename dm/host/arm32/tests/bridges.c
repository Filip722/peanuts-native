// Synthetic linked image. Exercise only the new force pass and dispatch.
#include "bridges.h"
#define DM_ARM32_IMPL
#include "arm32.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned calls;
static void init(void) { ++calls; }
static unsigned demo(void) { return 42; }
static void *lookup(const char *name) {
    if (!strcmp(name, "nndiagStartup")) return (void *)init;
    if (!strcmp(name, "_ZN2nn2oe24IsInStoreDemoModeEnabledEv")) return (void *)demo;
    return NULL;
}
static void *missing(const char *name) { (void)name; return NULL; }

static int priority;
static void set_priority(int value) { priority = value; }
static unsigned access_mask(unsigned mask) { return mask ^ 0x55555555u; }
static const char *const fs_names[] = {
    "_ZN2nn2fs26SetPriorityOnCurrentThreadENS0_8PriorityE",
    "_ZN2nn2fs6detail18IsEnabledAccessLogEj",
    "_ZN2nn2fs6detail18IsEnabledAccessLogEv",
};
static void *fs_lookup(const char *name) {
    if (!strcmp(name, fs_names[0])) return (void *)set_priority;
    if (!strcmp(name, fs_names[1])) return (void *)access_mask;
    if (!strcmp(name, fs_names[2])) return (void *)demo;
    return NULL;
}

static void test_fs_bridges(void) {
    A32Set *set = calloc(1, sizeof *set + sizeof(Module));
    assert(set);
    set->count = 1;
    Module *m = set->modules;
    uint32_t data[256] = {0};
    m->data = (uint8_t *)data;
    m->tag[SYMTAB] = 64;
    m->tag[STRTAB] = 256;
    m->tag[JMPREL] = 512;
    m->tag[PLTRELSZ] = 3 * 8;
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t off = 1 + i * 72;
        strcpy((char *)m->data + 256 + off, fs_names[i]);
        data[20 + i * 4] = off;
        m->data[80 + i * 16 + 12] = 0x12;
        data[128 + i*2] = 768 + 4*i;
        data[129 + i*2] = ((i + 1) << 8) | 22;
    }
    A32Bindings bindings;
    assert(!a32_bind_forced(&bindings, set, fs_lookup) && bindings.count == 3);
    uint32_t regs[4] = {0xfffffffe, 2, 3, 4};
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t slot = (data[192+i] - ARM32_HLE_BASE) / 4;
        assert(a32_call_forced(&bindings, slot, regs));
        if (!i) assert(priority == -2 && regs[0] == 0xfffffffe);
        if (i == 1) assert(regs[0] == 0xaaaaaaab);
        if (i == 2) assert(regs[0] == 42);
        assert(regs[1] == 2 && regs[2] == 3 && regs[3] == 4);
    }
    free(set);
    puts("PASS filesystem priority and access log bindings, scalar argument and return ABI");
}

int main(void) {
    test_fs_bridges();
    A32Set *set = calloc(1, sizeof *set + sizeof(Module));
    assert(set);
    set->count = 1;
    Module *m = set->modules;
    uint32_t image[256] = {0};
    m->data = (uint8_t *)image;
    m->tag[SYMTAB] = 64;
    m->tag[STRTAB] = 256;
    m->tag[REL] = 512;
    m->tag[RELSZ] = 8;
    m->tag[JMPREL] = 520;
    m->tag[PLTRELSZ] = 7 * 8;
    strcpy((char *)m->data + 257, "nndiagStartup");
    strcpy((char *)m->data + 280, "_ZN2nn2oe24IsInStoreDemoModeEnabledEv");
    strcpy((char *)m->data + 340, "unsupported");
    for (unsigned i = 0; i < 8; ++i) {
        unsigned sym = 1 + i;
        image[16 + sym * 4] = i == 1 ? 24 : i == 6 ? 84 : 1;
        uint8_t *s = m->data + 64 + sym * 16;
        s[12] = i == 2 ? 2 : i == 3 ? 0x11 : 0x12;
        s[13] = i == 4 ? 2 : 0;
        s[14] = 1; // even a defined SDK symbol can be overridden
        image[128 + 2*i] = 768 + 4*i;
        image[129 + 2*i] = (sym << 8) | (i == 0 ? 21 : i == 5 ? 2 : 22);
        image[192 + i] = 0x410000;
    }
    A32Bindings bindings;
    assert(a32_bind_forced(&bindings, set, missing) && image[192] == 0x410000);
    assert(!a32_bind_forced(&bindings, set, lookup) && bindings.count == 2);
    assert(image[192] == image[199] && image[192] != image[193]);
    for (unsigned i = 2; i <= 6; ++i) assert(image[192 + i] == 0x410000);
    uint32_t regs[4] = {1, 2, 3, 4};
    uint32_t slot = (image[192] - ARM32_HLE_BASE) / 4;
    assert(a32_call_forced(&bindings, slot, regs) && calls == 1 && regs[0] == 1);
    assert(a32_call_forced(&bindings, (image[193] - ARM32_HLE_BASE) / 4, regs));
    assert(regs[0] == 42 && regs[1] == 2 && regs[2] == 3 && regs[3] == 4);
    assert(!a32_call_forced(&bindings, 3, regs));
    assert(!a32_call_forced(&bindings, UINT32_MAX, regs));
    A32Bindings other = {0};
    assert(!a32_call_forced(&other, slot, regs));
    free(set);
    puts("PASS forced SDK calls, void and scalar ABI, missing targets, slot isolation and excluded relocations");
}
