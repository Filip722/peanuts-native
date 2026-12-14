"""The per-thread context block translated code reaches through x28 (byte offsets; plan 2's C struct must match, a test
pins it) and the exit reasons it stores before branching to the exit stub."""
from enum import IntEnum

R = 0x000             # u32 r[16]: spill area of the guest registers (the exit stub saves w0-w14 here)
NZCV = 0x040          # u32, AArch64 NZCV layout (bits 31-28)
Q = 0x044             # u32 0/1: the sticky saturation flag
GE = 0x048            # u32, bits 0-3
FPSCR = 0x04C
TPIDRURO = 0x050      # Horizon's ThreadLocalRegion pointer (guest address)
TPIDRURW = 0x054
EXIT_REASON = 0x058
EXIT_ARG = 0x05C
NEXT_PC = 0x060       # guest address to resume at
VFP = 0x100           # d[32], 8 bytes each (s[2n], s[2n+1] are d[n]'s low and high halves; q[n] = d[2n]:d[2n+1])
SIZE = 0x200


class Exit(IntEnum):
    LOOKUP = 1        # indirect or unresolved branch: target in NEXT_PC
    SVC = 2           # EXIT_ARG = the svc immediate, NEXT_PC = the following instruction
    MISS = 3          # the guest -> host table has no entry for NEXT_PC
    UNDEF = 4         # undecodable or untranslated: EXIT_ARG = the word, NEXT_PC = its address
    THUMB = 5         # a branch into Thumb code: NEXT_PC = the target
    BKPT = 6          # EXIT_ARG = the immediate
