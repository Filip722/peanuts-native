#pragma once
#include "loader_internal.h"

enum { A32_FORCE_FIRST = 0x8000, A32_FORCE_LIMIT = 64 };
typedef struct {
    void *functions[A32_FORCE_LIMIT];
    unsigned count;
} A32Bindings;

typedef void *(*A32Lookup)(const char *);
const char *a32_bind_forced(A32Bindings *bindings, A32Set *set, A32Lookup lookup);
int a32_call_forced(const A32Bindings *bindings, uint32_t slot, uint32_t *regs);
void *a32_find_host(const char *name);
