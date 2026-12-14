"""Fixed register map of translated code (plan 1, "Fixed interfaces"; plan 2's C exit stub must match).
Guest r0-r14 live in host w0-w14 (r0-r3 are AAPCS32's argument registers, so a bridge reads x0-x3). Guest pc is never in a
register. Guest NZCV lives in the host NZCV. x18 is never touched (Android's shadow call stack)."""
GUEST = tuple(range(15))      # host register of guest r0..r14
SCRATCH = (15, 16, 17, 22, 23, 24)   # free inside one guest instruction's translation
W15, W16, W17, W22, W23, W24 = SCRATCH
BASE = 25                     # the based-window base, if a game ever needs it (identity mapping leaves it free)
CODE_LO = 26                  # lowest guest code address the guest -> host table covers
TABLE = 27                    # guest -> host table base
CTX = 28                      # Ctx block
ZR = 31
