// Execute only the synthetic ELF fixtures. Code was linked into the test
// executable at build time. The loader's own buffers remain data.
#include "translate.h"
#define DM_ARM32_IMPL
#include "arm32.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

extern uint8_t guest0[], guest1[], guest2[], end0[], end1[], end2[];
static arm32_mod_desc_t *directory[65536];
static uint32_t input, service_pc, top, calls;

void arm32_svc_dispatch(uint32_t id, arm32_ctx_t *c) {
    assert(!calls && id == 0x42 && c->r[15] == service_pc + 4 && c->r[13] == top - 24);
    assert(c->r[0] == (input + 7u) * 5u);
    ++calls;
    c->r[0] += 13;
}
void arm32_hle_dispatch(uint32_t slot, arm32_ctx_t *c) {
    assert(calls == 1 && slot == 3 && c->r[15] == ARM32_HLE_BASE + 12 && c->r[14] == service_pc + 12);
    assert(c->r[0] == (input + 7u) * 5u + 13u);
    ++calls;
    c->r[0] ^= 0xa5a5a5a5u;
}
void arm32_bad_target(arm32_ctx_t *c) {
    (void)c;
    abort();
}
uint32_t arm32_fallback_insn(uint32_t pc, uint32_t op, arm32_ctx_t *c) {
    (void)pc;
    (void)op;
    (void)c;
    abort();
}
uint64_t arm32_read_cntpct(void) { abort(); }

void execute_test(const A32Set *s, const A32Translation *t) {
    uint8_t *code[] = {guest0, guest1, guest2}, *end[] = {end0, end1, end2};
    size_t page = sysconf(_SC_PAGESIZE), window = 1ull << 32;
    uint8_t *mem = mmap(NULL, window, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(mem != MAP_FAILED && (page == 16384 || page == 4096));
    arm32_mod_desc_t desc[3] = {0};
    for (unsigned i = 0; i < 3; ++i) {
        const A32Code *a = a32_code(t, i);
        uint32_t size;
        const uint8_t *image = a32_image(s, i, &size);
        assert(image && size <= 65536 && (uintptr_t)end[i] - (uintptr_t)code[i] == a->code_size);
        assert(!memcmp(a->code, code[i], a->code_size));
        uint8_t *dst = mem + a->guest_base;
        assert(!mprotect(dst, 65536, PROT_READ | PROT_WRITE));
        memcpy(dst, image, size);
        assert(!mprotect(dst, 65536, PROT_READ));
        desc[i] = (arm32_mod_desc_t){a->guest_base, a->text_size, code[i], a->index + 4, "guest", size, 0};
        directory[a->guest_base >> 16] = &desc[i];
    }
    uint32_t entry, ptr, first;
    assert(a32_symbol(s, 0, "test_entry", &entry) && a32_symbol(s, 0, "pointers", &ptr));
    assert(a32_symbol(s, 2, "service", &service_pc));
    memcpy(&first, mem + ptr, 4);
    const uint32_t values[] = {0, 11, 0x7fffffffu, 0xfffffffdu};
    for (unsigned k = 0; k < 2; ++k) {
        top = k ? 0xf0000000u : 0x18000000u;
        assert(!mprotect(mem + top - page, page, PROT_READ | PROT_WRITE));
        for (unsigned i = 0; i < 4; ++i) {
            arm32_ctx_t c = {.guest_base = mem,
                             .mod_dir = directory,
                             .svc_tramp = (void *)arm32_svc_trampoline,
                             .hle_tramp = (void *)arm32_hle_trampoline,
                             .cntpct_tramp = (void *)arm32_cntpct_trampoline,
                             .fallback_tramp = (void *)arm32_fallback_trampoline};
            calls = 0;
            c.r[0] = input = values[i];
            c.r[1] = first;
            c.r[4] = 0x12345678;
            c.r[13] = top;
            c.r[14] = ARM32_RETURN_SENTINEL;
            arm32_enter(&c, entry);
            assert(calls == 2 && c.r[0] == ((((input + 7u) * 5u + 13u) ^ 0xa5a5a5a5u) + 4u));
            assert(c.r[4] == 0x12345678 && c.r[13] == top && c.r[15] == ARM32_RETURN_SENTINEL &&
                   !c.host_sp_save);
        }
    }
    memset(directory, 0, sizeof directory);
    assert(!munmap(mem, window));
    puts("PASS 8/8 synthetic nested calls, mock SVC + HLE, zero fallback calls");
}
