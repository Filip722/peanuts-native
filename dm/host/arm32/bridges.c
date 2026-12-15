// Forced dispatch adapted from seedds/nxnative loader.c and hle_arm32.c.
// See LICENSE-nxnative. Apply to private linked data only, before map_bank.
#include "bridges.h"
#define DM_ARM32_IMPL
#include "arm32.h"
#include <string.h>

static const struct {
    const char *name;
    enum { A32_VOID, A32_U32, A32_VOID_I32, A32_U32_U32 } abi;
} table[] = {
#include "a32_forced.inc"
};
enum { COUNT = sizeof table / sizeof table[0] };
_Static_assert(COUNT <= A32_FORCE_LIMIT && A32_FORCE_FIRST + COUNT <= ARM32_HLE_MAX_SLOTS,
               "ARM32 force table overflow");

// a32_load_nso checked relocation ranges, writable destinations, symbol
// indices and immutable metadata. Keep ABS32 addends, local and hidden
// symbols, data symbols, direct branches and translated text untouched.
const char *a32_bind_forced(A32Bindings *bindings, A32Set *set, A32Lookup lookup) {
    *bindings = (A32Bindings){0};
    for (size_t i = 0; i < set->count; ++i) {
        Module *m = &set->modules[i];
        for (unsigned plt = 0; plt < 2; ++plt) {
            uint32_t bytes = m->tag[plt ? PLTRELSZ : RELSZ];
            uint32_t base = m->tag[plt ? JMPREL : REL];
            for (uint32_t off = 0; off < bytes; off += 8) {
                const uint8_t *r = m->data + base + off;
                uint32_t info = rd(r + 4), kind = info & 255;
                if (kind != 21 && kind != 22) continue; // GLOB_DAT, JUMP_SLOT
                const uint8_t *sym = m->data + m->tag[SYMTAB] + 16 * (info >> 8);
                if (!(sym[12] >> 4) || (sym[12] & 15) != 2 || (sym[13] & 3)) continue;
                const char *name = (const char *)m->data + m->tag[STRTAB] + rd(sym);
                for (unsigned j = 0; j < COUNT; ++j) {
                    if (strcmp(name, table[j].name)) continue;
                    if (!bindings->functions[j]) {
                        bindings->functions[j] = lookup(name);
                        if (!bindings->functions[j]) return "missing PN ARM32 host binding";
                        ++bindings->count;
                    }
                    uint32_t address = ARM32_HLE_BASE + 4 * (A32_FORCE_FIRST + j);
                    memcpy(m->data + rd(r), &address, sizeof address);
                    break;
                }
            }
        }
    }
    return NULL;
}

int a32_call_forced(const A32Bindings *bindings, uint32_t slot, uint32_t *regs) {
    unsigned i = slot - A32_FORCE_FIRST;
    if (i >= COUNT || !bindings->functions[i]) return 0;
    void *fn = bindings->functions[i];
    switch (table[i].abi) {
    case A32_VOID: ((void (*)(void))fn)(); break;
    case A32_U32: regs[0] = ((unsigned (*)(void))fn)(); break;
    case A32_VOID_I32: ((void (*)(int))fn)((int32_t)regs[0]); break;
    case A32_U32_U32: regs[0] = ((unsigned (*)(unsigned))fn)(regs[0]); break;
    }
    return 1;
}
