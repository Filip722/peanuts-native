/* See a32_load.h. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "a32_load.h"
#include "../fpslocker_plan.h"   /* the rows' parser */

enum { IMAGE_HEADER = 72, IMAGE_BUILD_ID = 40, FORMAT = 2, MODULE_ALIGN = 0x10000 };
enum { DT_NULL = 0, DT_PLTRELSZ = 2, DT_HASH = 4, DT_STRTAB = 5, DT_SYMTAB = 6, DT_INIT = 12, DT_REL = 17, DT_RELSZ = 18,
       DT_JMPREL = 23, DT_INIT_ARRAY = 25, DT_INIT_ARRAYSZ = 27, DT_MAX = 32 };
enum { R_ARM_ABS32 = 2, R_ARM_GLOB_DAT = 21, R_ARM_JUMP_SLOT = 22, R_ARM_RELATIVE = 23 };

static uint32_t rd(uint32_t a) { return *(volatile uint32_t *)(uintptr_t)a; }

static uint8_t *slurp(const char *dir, const char *name, const char *ext, size_t *len) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s%s", dir, name, ext);
    FILE *f = fopen(path, "rb");
    if (!f) { if (strcmp(ext, ".a32image")) a32_host_log("a32: cannot open %s", path); return NULL; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = n > 0 ? malloc((size_t)n) : NULL;
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = NULL; }
    fclose(f);
    if (!b) a32_host_log("a32: cannot read %s", path);
    *len = b ? (size_t)n : 0;
    return b;
}

/* the symbol index: every defined symbol of every module, the first module in load order winning */
typedef struct { const char *name; uint32_t addr; } sym_entry;
typedef struct { sym_entry *e; uint32_t mask; } sym_index;
static uint32_t fnv(const char *s) { uint32_t h = 2166136261u; while (*s) h = (h ^ (uint8_t)*s++) * 16777619u; return h; }
static uint32_t index_find(const sym_index *x, const char *name) {
    if (!x) return 0;
    for (uint32_t i = fnv(name) & x->mask;; i = (i + 1) & x->mask) {
        if (!x->e[i].name) return 0;
        if (!strcmp(x->e[i].name, name)) return x->e[i].addr;
    }
}

uint32_t a32_sym(a32_rt *rt, const char *name) { return index_find(rt->syms, name); }

static int parse_dynamic(a32_module *m, uint32_t dyn[DT_MAX], int have[DT_MAX]) {
    uint32_t b = m->base, mod0 = rd(b + 4);
    if (mod0 + 8 > m->size || memcmp((void *)(uintptr_t)(b + mod0), "MOD0", 4)) return -1;
    uint32_t at = b + mod0 + (uint32_t)(int32_t)rd(b + mod0 + 4);
    memset(have, 0, DT_MAX * sizeof *have);
    for (;; at += 8) {
        uint32_t tag = rd(at), val = rd(at + 4);
        if (tag == DT_NULL) break;
        if (tag < DT_MAX && !have[tag]) { have[tag] = 1; dyn[tag] = val; }
    }
    if (have[DT_SYMTAB] && have[DT_STRTAB]) {
        m->symtab = b + dyn[DT_SYMTAB]; m->strtab = b + dyn[DT_STRTAB];
        m->nsym = have[DT_HASH] ? rd(b + dyn[DT_HASH] + 4) : (dyn[DT_STRTAB] - dyn[DT_SYMTAB]) / 16;
    }
    m->init = have[DT_INIT] ? b + dyn[DT_INIT] : 0;
    m->init_array = have[DT_INIT_ARRAY] ? b + dyn[DT_INIT_ARRAY] : 0;
    m->init_array_n = have[DT_INIT_ARRAYSZ] ? dyn[DT_INIT_ARRAYSZ] / 4 : 0;
    return 0;
}

static const char *sym_name(const a32_module *m, uint32_t k) { return (const char *)(uintptr_t)(m->strtab + rd(m->symtab + 16 * k)); }
static int sym_defined(const a32_module *m, uint32_t k) { return (*(volatile uint16_t *)(uintptr_t)(m->symtab + 16 * k + 14)) != 0; }
static int sym_weak(const a32_module *m, uint32_t k) { return (*(volatile uint8_t *)(uintptr_t)(m->symtab + 16 * k + 12)) >> 4 == 2; }

static sym_index *build_index(a32_rt *rt) {
    uint32_t total = 0;
    for (int i = 0; i < rt->n_mods; i++) total += rt->mods[i].nsym;
    uint32_t cap = 16; while (cap < 2 * total + 16) cap <<= 1;
    sym_index *x = malloc(sizeof *x);
    if (!x || !(x->e = calloc(cap, sizeof *x->e))) { free(x); return NULL; }
    x->mask = cap - 1;
    for (int i = 0; i < rt->n_mods; i++) {
        a32_module *m = &rt->mods[i];
        for (uint32_t k = 1; k < m->nsym; k++) {
            if (!sym_defined(m, k)) continue;
            const char *name = sym_name(m, k);
            if (!*name) continue;
            uint32_t j = fnv(name) & x->mask;
            while (x->e[j].name && strcmp(x->e[j].name, name)) j = (j + 1) & x->mask;
            if (!x->e[j].name) { x->e[j].name = name; x->e[j].addr = m->base + rd(m->symtab + 16 * k + 4); }
        }
    }
    return x;
}

static int relocate(a32_rt *rt, a32_module *m, const uint32_t dyn[DT_MAX], const int have[DT_MAX], a32_bind_fn bind, void *user) {
    int unresolved = 0;
    uint32_t *cache = calloc(m->nsym ? m->nsym : 1, 4);
    uint8_t *done = calloc(m->nsym ? m->nsym : 1, 1);
    if (!cache || !done) { free(cache); free(done); return -1; }
    static const int tabs[2][2] = {{DT_REL, DT_RELSZ}, {DT_JMPREL, DT_PLTRELSZ}};
    for (int t = 0; t < 2; t++) {
        if (!have[tabs[t][0]]) continue;
        uint32_t lo = m->base + dyn[tabs[t][0]], n = have[tabs[t][1]] ? dyn[tabs[t][1]] / 8 : 0;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t off = rd(lo + 8 * i), info = rd(lo + 8 * i + 4), type = info & 0xFF, k = info >> 8;
            volatile uint32_t *P = (uint32_t *)(uintptr_t)(m->base + off);
            if (type == R_ARM_RELATIVE) { *P += m->base; continue; }
            if (type != R_ARM_ABS32 && type != R_ARM_GLOB_DAT && type != R_ARM_JUMP_SLOT) {
                a32_host_log("a32: %s: relocation type %u at %#x not supported", m->name, type, off);
                unresolved++; continue;
            }
            if (k >= m->nsym) { unresolved++; continue; }
            if (!done[k]) {
                const char *name = sym_name(m, k);
                uint32_t def = index_find(rt->syms, name), S = bind ? bind(user, name, (def ? A32_BIND_DEFINED : 0) | (sym_weak(m, k) ? A32_BIND_WEAK : 0)) : 0;
                if (!S) S = def;
                if (!S && !sym_weak(m, k)) { a32_host_log("a32: %s: unresolved symbol %s", m->name, name); unresolved++; }
                cache[k] = S; done[k] = 1;
            }
            if (type == R_ARM_ABS32) *P += cache[k]; else *P = cache[k];
        }
    }
    free(cache); free(done);
    return unresolved;
}

int a32_load(a32_rt *rt, const char *dir, const char *const *names, int n, a32_bind_fn bind, void *user) {
    struct part { uint8_t *img, *code, *table; size_t il, cl, tl; uint32_t size, bss, at; } *p = calloc((size_t)n, sizeof *p);
    int ret = -1;
    if (!p) return -1;
    uint64_t total = 0;
    for (int i = 0; i < n; i++) {
        if (!(p[i].img = slurp(dir, names[i], ".a32image", &p[i].il)) && !(p[i].img = slurp(dir, names[i], ".patched.bin", &p[i].il))) goto out;   /* a pack's name for it */
        if (!(p[i].code = slurp(dir, names[i], ".a32code", &p[i].cl))
            || !(p[i].table = slurp(dir, names[i], ".a32table", &p[i].tl))) goto out;
        uint32_t *h = (uint32_t *)p[i].img;
        if (p[i].il < IMAGE_HEADER || memcmp(p[i].img, "A32I", 4) || h[1] != FORMAT || IMAGE_HEADER + (size_t)h[2] != p[i].il) {
            a32_host_log("a32: %s.a32image: bad header", names[i]); goto out;
        }
        p[i].size = h[2]; p[i].bss = h[3]; p[i].at = (uint32_t)total;
        total += ((uint64_t)p[i].size + p[i].bss + MODULE_ALIGN - 1) & ~(uint64_t)(MODULE_ALIGN - 1);
    }
    if (total > 0xC0000000u) goto out;
    uint32_t base = a32_mem_reserve((uint32_t)total, 0x200000);
    if (!base || a32_mem_commit(base, (uint32_t)total, PROT_READ | PROT_WRITE)) { a32_host_log("a32: no room below 4 GB for %llu bytes of modules", (unsigned long long)total); goto out; }
    rt->mods = calloc((size_t)n, sizeof *rt->mods); rt->n_mods = n;
    if (!rt->mods) goto out;
    uint32_t (*dyn)[DT_MAX] = calloc((size_t)n, sizeof *dyn); int (*have)[DT_MAX] = calloc((size_t)n, sizeof *have);
    if (!dyn || !have) { free(dyn); free(have); goto out; }
    for (int i = 0; i < n; i++) {
        a32_module *m = &rt->mods[i];
        m->name = strdup(names[i]); m->base = base + p[i].at; m->size = p[i].size + p[i].bss;
        memcpy((void *)(uintptr_t)m->base, p[i].img + IMAGE_HEADER, p[i].size);
        for (int k = 0; k < 16; k++) snprintf(m->build_id + 2 * k, 3, "%02x", p[i].img[IMAGE_BUILD_ID + k]);
        if (parse_dynamic(m, dyn[i], have[i])) { a32_host_log("a32: %s: no MOD0 / dynamic section", m->name); free(dyn); free(have); goto out; }
        a32_host_log("a32: %s: base %#x size %#x", m->name, m->base, m->size);
    }
    if (!(rt->syms = build_index(rt))) { free(dyn); free(have); goto out; }
    int unresolved = 0;
    for (int i = 0; i < n; i++) {
        int u = relocate(rt, &rt->mods[i], dyn[i], have[i], bind, user);
        if (u < 0) { free(dyn); free(have); goto out; }
        unresolved += u;
    }
    free(dyn); free(have);
    for (int i = 0; i < n; i++) {
        a32_code_file cf;
        uint32_t size = rt->mods[i].size;
        if (a32_code_parse(p[i].code, p[i].cl, p[i].table, p[i].tl, &cf) || a32_module_map(&rt->mods[i], &cf, rt->mods[i].base, rt->mods[i].name)) {
            a32_host_log("a32: %s: bad or unmappable translation", names[i]); goto out;
        }
        rt->mods[i].size = size;
    }
    ret = unresolved;
out:
    for (int i = 0; i < n; i++) { free(p[i].img); free(p[i].code); free(p[i].table); }
    free(p);
    return ret;
}

int a32_option_patch(a32_module *m, const char *spec) {
    enum { BX_LR = 0xE12FFF1Eu };
    struct fpw_plan *p = malloc(sizeof *p);
    if (!p) return -5;
    int n = fpw_plan_parse(spec, m->build_id, p), bad = n < 0 ? n : p->clock || p->aux ? -4 : 0;
    const uint32_t *text = (const uint32_t *)(uintptr_t)(m->base + m->code_lo);
    for (unsigned i = 0; i < p->n && n > 0 && !bad; i++) {
        const struct fpw_insn *r = &p->row[i]; uint64_t k = (r->off - m->code_lo) / 4;
        if (r->where != 'm' || r->op != 'w' || r->word != BX_LR) bad = -4;
        else if (r->off < m->code_lo || k >= m->table_n || !m->table[k]) bad = -1;
        else if (text[k] != r->expected) bad = -2;
    }
    for (unsigned i = 0; i < p->n && n > 0 && !bad; i++) if (a32_module_ret(m, (uint32_t)p->row[i].off)) bad = -5;
    free(p);
    return bad ? bad : n;
}
