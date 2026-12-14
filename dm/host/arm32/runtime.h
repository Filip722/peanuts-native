// Experimental generic host ABI. Only for trusted, locally prepared packages.
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct NxArm32 NxArm32;
typedef struct {
    uint64_t title;
    uint32_t version;
    uint8_t revision[32]; // expected packer source revision
    uint8_t digest[32];   // independent SHA-256 of the entire file including its trailer
} NxArm32Pin;

typedef struct {
    uint32_t base, image_bytes, text_bytes, code_bytes, fallback;
    const char *name;
    const uint8_t *image; // borrowed, valid until close
} NxArm32Module;

typedef enum { NX_A32_INSPECT, NX_A32_EXECUTE } NxArm32Mode;
typedef enum { NX_A32_SVC, NX_A32_HLE } NxArm32Event;
// Clock reads, thread queries, worker lifecycle and thread waits are built in.
// Only the main thread may invoke this callback for other SVCs and HLE
// slots. A nonzero return resumes execution.
// Only r0-r3 may be written.
typedef int (*NxArm32Service)(void *user, NxArm32Event event, uint32_t id, uint32_t pc,
                              uint32_t args[4]);

#define NX_A32_API __attribute__((visibility("default")))
// Pin must come from a trusted source independent of the cache being loaded.
// One owner per instance. No concurrent, nested or callback-initiated calls.
// Workers persist across calls. Before inspecting an image between calls,
// wait for every worker that writes to it. Close wakes blocked workers and
// joins them. Main ExitThread returns zero and ends further entry.
NX_A32_API const char *nxhost_arm32_open(const char *path, const NxArm32Pin *pin, NxArm32Mode mode,
                                         NxArm32 **out);
NX_A32_API const NxArm32Module *nxhost_arm32_module(const NxArm32 *host, size_t index);
NX_A32_API const char *nxhost_arm32_call(NxArm32 *host, uint32_t pc, const uint32_t args[4],
                                         NxArm32Service service, void *user, uint32_t *result);
NX_A32_API void nxhost_arm32_close(NxArm32 *host);
#undef NX_A32_API
