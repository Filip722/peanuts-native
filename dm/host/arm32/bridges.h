#pragma once
#include "loader_internal.h"

enum { A32_FORCE_FIRST = 0x8000, A32_FORCE_LIMIT = 64 };
enum { A32_NVN_FIRST = 0x9000, A32_NVN_LIMIT = 1024 };
typedef void *(*A32GuestMap)(uint32_t addr, uint32_t size, int write);
typedef struct {
    void *nvn[A32_NVN_LIMIT];
    void *(*nvn_loader)(const char *);
    struct A32Pool *pools;
    unsigned pool_count, pool_logs;
    struct A32Descriptor *descriptors;
    unsigned descriptor_count, descriptor_logs;
    void *display, *layer, *native_window;
    A32GuestMap map;
    unsigned sdk_major;
    void *functions[A32_FORCE_LIMIT];
    unsigned count;
} A32Bindings;

typedef void *(*A32Lookup)(const char *);
const char *a32_bind_forced(A32Bindings *bindings, A32Set *set, A32Lookup lookup);
// The SDK event constructor can call back into the kernel. Release the
// instance lock before handling this result.
enum { A32_CALL_VSYNC = 2 };
// Return 1 on success, 0 for a missing slot, negative on invalid or unsupported calls.
int a32_call_nvn(A32Bindings *bindings, uint32_t slot, uint32_t *regs);
int a32_boot_nvn(A32Bindings *bindings, void *loader, uint32_t *regs);
int a32_call_forced(A32Bindings *bindings, uint32_t slot, uint32_t *regs);
int a32_pool_overlaps(const A32Bindings *b, uint32_t addr, uint32_t bytes);
void a32_close_pools(A32Bindings *b);
void *a32_find_host(const char *name);
