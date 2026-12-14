// Opt-in Android route for the synthetic pack only. Its pin is a build input,
// never a command line argument or a digest read from the launch directory.
#include "launch.h"
#include "fixture.h"
#include <stdio.h>
#include <string.h>

int a32_launch_fixture(int argc, char **argv) {
    if (argc != 3 || !argv || !argv[1] || strcmp(argv[1], "--arm32-fixture") ||
        !argv[2] || !*argv[2]) return 2;
    NxArm32 *h = NULL;
    const char *err = nxhost_arm32_open(argv[2], &trusted, NX_A32_EXECUTE, &h);
    if (!err) {
        const NxArm32Module *m = nxhost_arm32_module(h, 0);
        if (!m || m->image_bytes < 0x18080 + 12 || !nxhost_arm32_module(h, 1) ||
            nxhost_arm32_module(h, 2)) err = "unexpected module layout";
        if (!err) err = a32_run_main(h);
        const uint32_t expected[] = {0x1002, 42, 42};
        if (!err && memcmp(m->image + 0x18080, expected, sizeof expected))
            err = "missing worker completion";
    }
    nxhost_arm32_close(h);
    if (err) {
        fprintf(stderr, "[a32] FAIL %s\n", err);
        return 1;
    }
    fprintf(stderr, "[a32] PASS pinned launch | 2 modules | worker joined | guest exited\n");
    return 0;
}
