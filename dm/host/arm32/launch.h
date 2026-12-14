#pragma once
#include "runtime.h"

// Process entry for a freshly opened, trusted executable. No callback fallback.
const char *a32_run_main(NxArm32 *h);
#ifdef NX_ARM32_LAUNCH_FIXTURE
int a32_launch_fixture(int argc, char **argv);
#endif
