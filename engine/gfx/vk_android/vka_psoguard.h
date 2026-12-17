// PEANUTS: the preparing step guard (vka_psoguard.h)
// The preparing step's MemAvailable floor (vka_pso.c pp_prepare), free of Vulkan so the unit tests (engine/host/tests/t_android_psoguard.c) can check it. The step's
// other guard, the programs a killed run was inside (<parts cache>.inflight / .skip), is crates/rt-gpu-hal prep_guard.rs.
// Before each program the step checks MemAvailable, and stops (Play anyway) under a floor, so that the programs after a heavy one do not start on a phone that has
// nothing left.
#ifndef VKA_PSOGUARD_H
#define VKA_PSOGUARD_H
#include <stdint.h>

enum { VKPG_MIN_AVAIL_MB = 1024 };   // default floor of MemAvailable (DM_VK_PSO_PREP_MIN_AVAIL_MB; 0 = no check)
// 1 = stop the step: MemAvailable (MiB; 0 = not known) is under the floor (0 = no check)
static inline int vkpg_low_mem(uint64_t avail_mb, uint64_t floor_mb) { return floor_mb && avail_mb && avail_mb < floor_mb; }
#endif
