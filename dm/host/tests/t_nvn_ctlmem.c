// The control memory a recording reports (dm/gfx/nvn/nvn_ctlmem.h; hle_nvn.c nvnCommandBufferGetControlMemoryUsed). Pikmin 3 Deluxe submits a command list only when its
// recording used control memory (main+0x894a8c): told 0 for all, it recorded about 1,860 lists a frame at its title and submitted none of them
#include <stdio.h>
#include "../../gfx/nvn/nvn_ctlmem.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void) {
    CHECK(nvn_ctl_used(1, 0x30, 0x1000) > 0, "a list with commands reports no control memory used: the game takes it for empty");
    CHECK(nvn_ctl_used(1, 0x30, 0x1000) <= 0x20, "more than the 32 bytes the game rounds a list's use up to");
    CHECK(nvn_ctl_used(1, 0, 0x1000) == 0, "nothing recorded, but control memory used");
    CHECK(nvn_ctl_used(1, 8, 0x1000) == 0, "an empty recording (its END only) used control memory");
    CHECK(nvn_ctl_used(1, 0x30, 0) == 0 && nvn_ctl_used(1, 0x30, 4) <= 4, "more used than the game gave");
    CHECK(nvn_ctl_used(0, 0x30, 0x1000) == 0, "a 64-bit game's answer changed");
    if (!fails) printf("t_nvn_ctlmem: ok\n");
    return fails != 0;
}
