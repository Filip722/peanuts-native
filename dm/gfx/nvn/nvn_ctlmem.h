// The control memory a command buffer reports as used. The host's records lie in command memory only, so none is, and 64-bit games are told so. A 32-bit game (dm_guest_ptr4)
// may take a list that used none for an empty one and never submit it (Pikmin 3 Deluxe, main+0x894a8c), where NVN uses some for every list with a command in it: it is told
// one 8-byte entry. used: the recorded bytes, the 8-byte END among them; size: the control memory the game gave. Tested by dm/host/tests/t_nvn_ctlmem.c
#ifndef NVN_CTLMEM_H
#define NVN_CTLMEM_H
#include <stddef.h>
#include <stdint.h>
enum { NVN_CTL_ENTRY = 8, NVN_CTL_END = 8 };
static inline size_t nvn_ctl_used(int guest32, uint64_t used, size_t size) {
    return guest32 && used > NVN_CTL_END && size >= NVN_CTL_ENTRY ? NVN_CTL_ENTRY : 0;
}
#endif
