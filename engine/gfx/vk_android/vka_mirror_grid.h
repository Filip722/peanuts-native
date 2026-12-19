#pragma once
#include <stdint.h>

// The shader numbers words across rows and discards padding in the last workgroup row.
static inline int vka_mirror_grid(uint64_t groups, uint32_t max_x, uint32_t max_y, uint32_t *x, uint32_t *y) {
    if (!groups || groups > (uint64_t)max_x * max_y) return 0;
    *y = (uint32_t)((groups + max_x - 1) / max_x);
    *x = (uint32_t)((groups + *y - 1) / *y);
    return 1;
}
