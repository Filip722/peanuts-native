// Only the opt-in generic PN host links this adapter. Standalone tests
// supply their own tick source without bringing in the Android host.
#include "../dm.h"

uint64_t a32_system_tick(void) {
    guest_clock_read_wait();
    return guest_ticks();
}

uint64_t a32_entropy64(void) {
    extern uint64_t dm_entropy64(void);
    return dm_entropy64();
}
