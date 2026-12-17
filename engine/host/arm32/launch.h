#pragma once
#include "runtime.h"

// Resolve the fixed file in a dedicated package directory. The pin must be
// independent of the directory, even after successful launcher preflight.
const char *a32_open_package(const char *dir, const NxArm32Pin *pin, NxArm32 **out);

// App-private layout only. Attach the optional read-only sibling image.
const char *a32_open_prepared(const char *dir, const NxArm32Pin *pin, NxArm32 **out);

// Process entry for a freshly opened, trusted executable. No callback fallback.
const char *a32_run_main(NxArm32 *h);
#ifdef NX_ARM32_PREPARED
int a32_launch_prepared(int argc);
#endif
#ifdef NX_ARM32_LAUNCH_FIXTURE
int a32_launch_fixture(int argc, char **argv);
#endif
