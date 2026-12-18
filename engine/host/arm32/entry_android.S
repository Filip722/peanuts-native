// Keep the dispatcher's live w17 intact across the direct branch to HLE.
#include "entry_elf.S"
.hidden arm32_dispatch_indirect
.hidden arm32_hle_trampoline
