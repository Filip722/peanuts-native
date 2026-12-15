/* The a32 runtime core: translated modules (dm/tools/a32, format 2) and the loop that runs guest code through them. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "a32_ctx.h"
#include "a32_host.h"

typedef struct a32_module {
    const char *name;
    char build_id[33];          /* the first 16 bytes, in hex */
    uint32_t base, size;        /* guest image: load address (guest == host address, below 4 GB) and size */
    uint32_t code_lo;           /* module offset of the first table entry */
    uint8_t *code;              /* the translated code, executable */
    size_t code_size;
    const uint32_t *table;      /* per text word from code_lo: code offset of its translation, 0 = none */
    uint32_t table_n;
    uint32_t init, init_array, init_array_n;   /* DT_INIT, DT_INIT_ARRAY (guest addresses, 0 if none) and its count */
    uint32_t symtab, strtab, nsym;             /* the dynamic symbol table (guest addresses) */
} a32_module;

typedef struct a32_rt {
    a32_module *mods; int n_mods;
    uint32_t bridge_lo, bridge_hi;   /* guest addresses that stand for host functions: a call there stops BRIDGE */
    uint32_t stop_pc;                /* the return address a32_call gives guest code: reaching it stops RETURN */
    void *syms;                      /* a32_load's symbol index */
} a32_rt;

enum a32_stop { A32_STOP_RETURN, A32_STOP_BRIDGE, A32_STOP_SVC_UNHANDLED, A32_STOP_MISS, A32_STOP_UNDEF, A32_STOP_THUMB, A32_STOP_BKPT };
const char *a32_stop_name(int stop);

/* the .a32code / .a32table files of one module, parsed in place */
typedef struct a32_code_file {
    uint32_t code_lo, code_size, n_relocs, table_n;
    const uint8_t *code; const uint32_t *relocs, *table;
} a32_code_file;
int a32_code_parse(const uint8_t *code_file, size_t code_len, const uint8_t *table_file, size_t table_len, a32_code_file *out);
/* copies the code into executable memory, rebased for a module loaded at base, with the exit and jump stubs in its veneers */
int a32_module_map(a32_module *m, const a32_code_file *f, uint32_t base, const char *name);

/* from now on the guest function at module offset off returns at once (its first word is bx lr). 0, or -1: no translation starts there */
int a32_module_ret(a32_module *m, uint32_t off);

/* runs guest code from pc until stop_pc, a bridge address or an exit the host does not serve; returns an a32_stop.
   c->next_pc is the guest address it stopped at. */
int a32_run(a32_rt *rt, a32_ctx *c, uint32_t pc);
/* an AAPCS32 call of fn with argc 32-bit arguments (past four: on the guest stack), lr = rt->stop_pc; returns r0 */
uint32_t a32_call(a32_rt *rt, a32_ctx *c, uint32_t fn, int argc, const uint32_t *argv, int *stop);
/* the module holding guest address a, or NULL */
a32_module *a32_module_of(a32_rt *rt, uint32_t a);

/* the guest address whose translation holds host address host_pc (the start of the nearest translation at or before it), and its module in *m
   (if m); 0 when host_pc is in no module's code */
uint32_t a32_guest_pc_of(a32_rt *rt, const void *host_pc, a32_module **m);

/* a32_entry.S */
void a32_enter(a32_ctx *c, const void *host_pc);
void a32_exit_stub(void);
void a32_jump_stub(void);
/* what the jump stub looks guest addresses up in: for each 64 KB of them, the module's table from there on and its code (no table: no module) */
typedef struct a32_page { const uint32_t *table; const uint8_t *code; } a32_page;
extern a32_page a32_index[65536] __attribute__((visibility("hidden")));
