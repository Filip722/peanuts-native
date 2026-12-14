/* Loads a 32-bit game's modules as Prepare wrote them (<dir>/<name>.a32image, .a32code, .a32table): one region below
   4 GB holds every image and its bss, identity-mapped; the ELF32 relocations are applied; each translation is mapped. */
#pragma once
#include "a32_rt.h"
#include "a32_mem.h"

/* asked for every symbol a relocation names, defined somewhere (defined = 1) or not: the guest address of a host
   function standing in for it (a bridge address), or 0 to take the module definition */
typedef uint32_t (*a32_bind_fn)(void *user, const char *name, int defined);

/* fills rt->mods / n_mods; returns the number of symbols neither defined nor bound (each logged), -1 on an error */
int a32_load(a32_rt *rt, const char *dir, const char *const *names, int n, a32_bind_fn bind, void *user);
/* a symbol defined by a loaded module (the first in load order), 0 if none */
uint32_t a32_sym(a32_rt *rt, const char *name);
