// Device test of the a32 module loader (dm/host/a32/test/build.sh): the synthetic set of dm/tools/tests/a32_loadset.py.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "../a32_load.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int a32_host_svc(a32_ctx *c, uint32_t num) { (void)c; (void)num; return 0; }
int a32_host_undef(a32_ctx *c, uint32_t word) { (void)c; (void)word; return 0; }
int a32_host_miss(a32_ctx *c, uint32_t pc) { (void)c; (void)pc; return 0; }
int a32_host_bridge(a32_ctx *c, uint32_t slot) { (void)c; (void)slot; return 0; }   // no host functions here: a bridge call stops the run
void a32_host_log(const char *fmt, ...) { va_list a; va_start(a, fmt); vprintf(fmt, a); va_end(a); printf("\n"); }

static uint32_t bridge_lo;
static int bound_host_fn, asked_defined_a_get, opt_fn_flags = -1;
static uint32_t bind(void *user, const char *name, int defined) {
    (void)user;
    if (!strcmp(name, "opt_fn")) opt_fn_flags = defined;
    if (!strcmp(name, "host_fn")) { bound_host_fn++; return bridge_lo + 0x10; }
    if (!strcmp(name, "a_get") && (defined & A32_BIND_DEFINED)) asked_defined_a_get++;
    return 0;
}

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : "loadset";
    static a32_rt rt;
    bridge_lo = 0xFFF00000u; rt.bridge_lo = bridge_lo; rt.bridge_hi = bridge_lo + 0x10000; rt.stop_pc = 0xFFFF0000u;
    const char *names[] = {"a", "b"};
    int unresolved = a32_load(&rt, dir, names, 2, bind, NULL);
    CHECK(unresolved == 0, "a32_load: %d", unresolved);
    if (unresolved < 0) { printf("FAIL\n"); return 1; }
    CHECK(rt.n_mods == 2, "modules %d", rt.n_mods);
    for (int i = 0; i < rt.n_mods; i++) CHECK(rt.mods[i].base && rt.mods[i].base % 0x10000 == 0, "base of %s %#x", rt.mods[i].name, rt.mods[i].base);
    CHECK(rt.mods[0].base + rt.mods[0].size <= rt.mods[1].base || rt.mods[1].base + rt.mods[1].size <= rt.mods[0].base, "overlap");
    CHECK(opt_fn_flags == A32_BIND_WEAK, "opt_fn (weak, defined nowhere) asked with flags %d, want A32_BIND_WEAK", opt_fn_flags);
    CHECK(bound_host_fn >= 1 && asked_defined_a_get >= 1, "bind calls: host_fn %d, a_get (defined) %d", bound_host_fn, asked_defined_a_get);

    uint32_t b_main = a32_sym(&rt, "b_main"), a_get = a32_sym(&rt, "a_get");
    CHECK(b_main && a32_module_of(&rt, b_main) == &rt.mods[1], "b_main %#x", b_main);
    CHECK(a_get && a32_module_of(&rt, a_get) == &rt.mods[0], "a_get %#x", a_get);
    CHECK(a32_sym(&rt, "nope") == 0, "unknown symbol");

    static a32_ctx c;
    uint32_t stack = a32_mem_reserve(0x10000, 0x10000);
    a32_mem_commit(stack, 0x10000, 3);
    c.r[13] = stack + 0x10000;
    int stop;
    a32_call(&rt, &c, b_main, 0, NULL, &stop);
    CHECK(stop == A32_STOP_BRIDGE && c.next_pc == bridge_lo + 0x10, "b_main: stop %s at %#x, want BRIDGE at host_fn", a32_stop_name(stop), c.next_pc);
    c.r[0] = 1000;
    stop = a32_run(&rt, &c, c.r[14]);
    CHECK(stop == A32_STOP_RETURN && c.r[0] == 2312, "b_main: stop %s r0 %u, want RETURN 2312", a32_stop_name(stop), c.r[0]);

    // option patches: a_get's first word (mov r0, #7) replaced by bx lr, so it returns what r0 held (b_main calls it with r0 = 0, its argument)
    a32_module *a = &rt.mods[0]; char spec[256]; uint32_t off = a_get - a->base;
    CHECK(strlen(a->build_id) == 32, "build ID of a: \"%s\"", a->build_id);
#define SPEC(id, old, new) (snprintf(spec, sizeof spec, "%s,m%#x,%s,%s", id, off, old, new), spec)
    CHECK(a32_option_patch(a, NULL) == 0 && a32_option_patch(a, "") == 0, "no rows");
    char other[33]; snprintf(other, sizeof other, "%032d", 1);
    CHECK(a32_option_patch(a, SPEC(other, "0700a0e3", "1eff2fe1")) == 0, "another build's row");
    CHECK(a32_option_patch(a, SPEC(a->build_id, "0800a0e3", "1eff2fe1")) < 0, "another expected word");
    CHECK(a32_option_patch(a, SPEC(a->build_id, "0700a0e3", "0800a0e3")) < 0, "a word other than bx lr");
    CHECK(a32_option_patch(a, "nonsense") < 0, "a malformed row");
    c.r[0] = 5; a32_call(&rt, &c, a_get, 0, NULL, &stop);
    CHECK(stop == A32_STOP_RETURN && c.r[0] == 7, "a_get before the patch: %u, want 7", c.r[0]);
    CHECK(a32_option_patch(a, SPEC(a->build_id, "0700a0e3", "1eff2fe1")) == 1, "the row");
    uint32_t arg = 5; a32_call(&rt, &c, a_get, 1, &arg, &stop);
    CHECK(stop == A32_STOP_RETURN && c.r[0] == 5, "a_get patched: stop %s r0 %u, want RETURN 5", a32_stop_name(stop), c.r[0]);

    printf(fails ? "FAIL (%d)\n" : "PASS\n", fails);
    return fails != 0;
}
