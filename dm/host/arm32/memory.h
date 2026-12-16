// Internal to the optional host. The instance lock serializes memory services.
#pragma once
#include <stdint.h>

enum { A32_PAGE = 4096, A32_PAGES = 1 << 20, A32_MOVES = 64 };
typedef struct {
    uint32_t dst, src, size;
    int in_use;
} A32Move;

typedef struct {
    uint8_t *window;
    uint32_t host_page, heap, pool;
    int failed;
    A32Move moves[A32_MOVES];
    uint8_t kind[A32_PAGES];
} A32Memory;

void a32_mem_module(A32Memory *m, uint32_t addr, uint32_t bytes, unsigned segment);
void a32_mem_thread(A32Memory *m, uint32_t top, uint32_t size, uint32_t tls, int add);
A32Move *a32_mem_stack(A32Memory *m, uint32_t top);
int a32_mem_free(const A32Memory *m, uint32_t addr, uint32_t bytes);
int a32_mem_access(const A32Memory *m, uint32_t addr, uint32_t bytes, int write);
int a32_mem_fast_ok(const A32Memory *m, uint32_t addr, uint32_t bytes, int write);
uint32_t a32_mem_change(A32Memory *m, unsigned id, uint32_t r[4]);
// Pin an owned writable heap span until the transfer handle closes.
uint32_t a32_mem_pin(A32Memory *m, uint32_t addr, uint32_t bytes, uint32_t permission);
uint32_t a32_mem_unpin(A32Memory *m, uint32_t addr, uint32_t bytes);
void a32_mem_query(const A32Memory *m, uint32_t addr, void *out);
