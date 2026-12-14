// Only the opt-in generic PN host links this adapter. Standalone tests
// supply their own tick source without bringing in the Android host.
#include "../dm.h"

uint64_t a32_system_tick(void) {
    guest_clock_read_wait();
    return guest_ticks();
}
