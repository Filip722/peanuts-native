#include <assert.h>
#include "../vk_android/vka_mirror_grid.h"

int main(void) {
    uint32_t x, y;
    assert(vka_mirror_grid(65535, 65535, 1, &x, &y) && x == 65535 && y == 1);
    // Skywalker Saga's 16 MiB BC6H levels cross the device's X limit by one group.
    assert(vka_mirror_grid(65536, 65535, 2, &x, &y) && x == 32768 && y == 2);
    assert(vka_mirror_grid(65537, 65535, 2, &x, &y) && x == 32769 && y == 2);
    assert(!vka_mirror_grid(65536, 65535, 1, &x, &y));
    assert(!vka_mirror_grid(0, 65535, 2, &x, &y));
    return 0;
}
