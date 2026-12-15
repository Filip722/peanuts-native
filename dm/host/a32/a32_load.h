/* Loads a 32-bit game's modules as Prepare wrote them (<dir>/<name>.a32image (in a pack: <name>.patched.bin), .a32code, .a32table): one region below
   4 GB holds every image and its bss, identity-mapped; the ELF32 relocations are applied; each translation is mapped. */
#pragma once
#include "a32_rt.h"
#include "a32_mem.h"

/* asked for every symbol a relocation names, with flags: A32_BIND_DEFINED if a loaded module defines it, A32_BIND_WEAK
   if the reference is weak. Returns the guest address of a host function standing in for it (a bridge address), or 0
   for the module definition (a weak reference nothing defines is then 0, as on the console) */
enum { A32_BIND_DEFINED = 1, A32_BIND_WEAK = 2 };
typedef uint32_t (*a32_bind_fn)(void *user, const char *name, int flags);

/* fills rt->mods / n_mods; returns the number of symbols neither defined nor bound (each logged), -1 on an error */
int a32_load(a32_rt *rt, const char *dir, const char *const *names, int n, a32_bind_fn bind, void *user);
/* a symbol defined by a loaded module (the first in load order), 0 if none */
uint32_t a32_sym(a32_rt *rt, const char *name);
/* a profile's option_patch rows (DM_OPTION_PATCHES) for a module: "<build ID>,m<offset>,<expected word>,<word>;...", words as bytes in hex. The code is already
   translated, so the one replacement it takes is bx lr (1eff2fe1) at a function's first word: the function returns at once. Returns the rows applied (0: none
   for this build), or a negative number with nothing changed: a malformed row, another expected word, another replacement, no translation there */
int a32_option_patch(a32_module *m, const char *spec);
