// the 64-bit svc handler of a test host that serves none
#include <stdint.h>
int a32_host_svc64(uint32_t num, uint64_t *regs) { (void)num; (void)regs; return 0; }
