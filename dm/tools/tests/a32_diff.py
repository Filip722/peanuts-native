"""Differential harness for the a32 translator: the same starting state run as A32 in Unicorn's ARM mode and, translated,
as A64 in Unicorn's ARM64 mode, then compared. Also a tiny A32 assembler for test words. PC test bench only (Unicorn)."""
import random
import struct
import sys
from pathlib import Path
from typing import NamedTuple

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from a32 import ctx as C   # noqa: E402

try:
    import unicorn as U
    from unicorn import arm_const as UA, arm64_const as U64
except ImportError:
    U = None

A32_CODE = 0x10000        # guest code (A32 run) and the guest address the translator is told
DATA = 0x200000           # guest data window, the same address in both runs (identity mapping)
DATA_SIZE = 0x10000
CTX = 0x300000            # Ctx block (x28)
HOST = 0x400000           # translated code
STUB = 0x480000           # exit stub: the A64 run stops when it gets here
TABLE = 0x500000          # guest -> host table (x27); code_lo (x26) = A32_CODE

CONDS = {'eq': 0, 'ne': 1, 'cs': 2, 'cc': 3, 'mi': 4, 'pl': 5, 'vs': 6, 'vc': 7, 'hi': 8, 'ls': 9, 'ge': 10, 'lt': 11,
         'gt': 12, 'le': 13, 'al': 14}
DP = {'and': 0, 'eor': 1, 'sub': 2, 'rsb': 3, 'add': 4, 'adc': 5, 'sbc': 6, 'rsc': 7, 'tst': 8, 'teq': 9, 'cmp': 10,
      'cmn': 11, 'orr': 12, 'mov': 13, 'bic': 14, 'mvn': 15}
SHIFT = {'lsl': 0, 'lsr': 1, 'asr': 2, 'ror': 3}


# --- tiny A32 assembler for tests

def dp_imm(op, s, n, d, rot, imm8, c='al'):
    return CONDS[c] << 28 | 1 << 25 | DP[op] << 21 | s << 20 | n << 16 | d << 12 | rot << 8 | imm8


def dp_reg(op, s, n, d, m, shift='lsl', imm5=0, c='al'):
    return CONDS[c] << 28 | DP[op] << 21 | s << 20 | n << 16 | d << 12 | imm5 << 7 | SHIFT[shift] << 5 | m


def dp_rsr(op, s, n, d, m, shift, rs, c='al'):
    return CONDS[c] << 28 | DP[op] << 21 | s << 20 | n << 16 | d << 12 | rs << 8 | SHIFT[shift] << 5 | 1 << 4 | m


def b(frm, to, c='al', link=False):
    return CONDS[c] << 28 | (0xB if link else 0xA) << 24 | ((to - frm - 8) >> 2) & 0xFFFFFF


def bx(m, c='al'): return CONDS[c] << 28 | 0x012FFF10 | m
def blx(m, c='al'): return CONDS[c] << 28 | 0x012FFF30 | m


def asm(name, c='al', **fields):
    """An A32 word from a handler's dynarmic pattern (arm_table.py): fixed bits as the pattern has them, '-' as 0, each
    field letter's value spread over its bits most significant first; 'c' is the condition (a name or a number)"""
    from a32.arm_table import ARM, VFP, ASIMD
    pattern = next(r[2] for r in ARM + VFP + ASIMD if r[0] == name)
    vals = dict(fields)
    if 'c' in pattern: vals['c'] = CONDS[c] if isinstance(c, str) else c
    word, left = 0, {}
    for ch in pattern:
        if ch in '01-': continue
        left[ch] = left.get(ch, 0) + 1
    for i, ch in enumerate(pattern):
        bit = 31 - i
        if ch == '1': word |= 1 << bit
        elif ch not in '0-':
            left[ch] -= 1
            word |= (vals.get(ch, 0) >> left[ch] & 1) << bit
    return word


FPSCR_MASK = 0xFFC00000   # NZCV, QC, AHP, DN, FZ, RMode: the cumulative exception flags are not modelled
FP32 = [0x00000000, 0x80000000, 0x3F800000, 0xBF800000, 0x7F800000, 0xFF800000, 0x7FC00000, 0xFFC00001, 0x7F800001,
        0x7FA00000, 0x00000001, 0x80000001, 0x007FFFFF, 0x00800000, 0x7F7FFFFF, 0x40490FDB, 0x4B000000, 0xCF000000,
        0x4F800000, 0x3EFFFFFF, 0x3F000000, 0x40000000]
FP64 = [0, 1 << 63, 0x3FF0000000000000, 0xBFF0000000000000, 0x7FF0000000000000, 0xFFF0000000000000, 0x7FF8000000000000,
        0xFFF8000000000001, 0x7FF0000000000001, 0x7FF4000000000000, 1, (1 << 63) | 1, 0x000FFFFFFFFFFFFF,
        0x0010000000000000, 0x7FEFFFFFFFFFFFFF, 0x400921FB54442D18, 0x41E0000000000000, 0xC1E0000000200000,
        0x41F0000000000000, 0x3FE0000000000000, 0x4330000000000000, 0x3FDFFFFFFFFFFFFF]
FPSCR_MODES = [0, 1 << 24, 1 << 25, 3 << 24, 1 << 22, 2 << 22, 3 << 22, 0x03C00000]


def random_fp(rng):
    """d0-d31: each either two single-precision values or one double, from FP32/FP64 or random bits"""
    out = []
    for _ in range(32):
        k = rng.randrange(3)
        if k == 0: out.append(rng.choice(FP32) | rng.choice(FP32) << 32)
        elif k == 1: out.append(rng.choice(FP64))
        else: out.append(rng.getrandbits(64))
    return tuple(out)


# --- states

class State(NamedTuple):
    regs: tuple        # r0-r14
    nzcv: int          # bits 31-28
    mem: bytes         # the data window
    exit: tuple = ()   # A64 run only: (reason, arg, next_pc)
    q: int = 0         # the sticky saturation flag
    ge: int = 0        # GE[3:0]
    d: tuple = ()      # d0-d31 as u64 (empty: the run does not touch VFP state)
    fpscr: int = 0     # compared under FPSCR_MASK


SPECIAL = (0, 1, 2, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 31, 32, 33, 63, 64, 255, 256, 0x80000001)


def random_state(rng, mem=True):
    regs = tuple(rng.choice(SPECIAL) if rng.random() < 0.25 else rng.getrandbits(32) for _ in range(15))
    return State(regs, rng.getrandbits(4) << 28, bytes(rng.getrandbits(8) for _ in range(256)) * (DATA_SIZE // 256) if mem else bytes(DATA_SIZE),
                 (), rng.getrandbits(1), rng.getrandbits(4))


class Runner:
    def __init__(self):
        global A32_REGS
        A32_REGS = [UA.UC_ARM_REG_R0 + i for i in range(13)] + [UA.UC_ARM_REG_SP, UA.UC_ARM_REG_LR]   # not contiguous in Unicorn
        self.a32 = U.Uc(U.UC_ARCH_ARM, U.UC_MODE_ARM)
        self.a32.ctl_set_cpu_model(UA.UC_CPU_ARM_MAX)   # ARMv8 AArch32 (VSEL, VMAXNM, ...), as the Switch's cores
        self.a32.mem_map(A32_CODE, 0x10000)
        self.a32.mem_map(DATA, DATA_SIZE)
        self.a64 = U.Uc(U.UC_ARCH_ARM64, U.UC_MODE_ARM)
        for at, size in ((A32_CODE, 0x10000), (DATA, DATA_SIZE), (CTX, 0x1000), (HOST, 0x80000), (STUB, 0x1000), (TABLE, 0x10000)):
            self.a64.mem_map(at, size)
        self.a64.mem_write(STUB, struct.pack('<I', 0xD4200000 | 0xA32 << 5))

    def run_a32(self, words, st):
        u = self.a32
        u.mem_write(A32_CODE, b''.join(struct.pack('<I', w) for w in words))
        u.ctl_remove_cache(A32_CODE, A32_CODE + 0x10000)   # Unicorn keeps translated blocks across mem_write
        u.mem_write(DATA, st.mem)
        u.reg_write(UA.UC_ARM_REG_CPSR, st.nzcv | st.q << 27 | st.ge << 16 | 0x10)   # first: entering user mode switches the banked sp and lr
        for r, v in zip(A32_REGS, st.regs): u.reg_write(r, v)
        if st.d:
            u.reg_write(UA.UC_ARM_REG_FPEXC, 0x40000000)
            u.reg_write(UA.UC_ARM_REG_FPSCR, st.fpscr)
            for i, v in enumerate(st.d): u.reg_write(UA.UC_ARM_REG_D0 + i, v)
        u.emu_start(A32_CODE, A32_CODE + 4 * len(words))
        regs = tuple(u.reg_read(r) for r in A32_REGS)
        cpsr = u.reg_read(UA.UC_ARM_REG_CPSR)
        d, fpscr = (), 0
        if st.d:
            d = tuple(u.reg_read(UA.UC_ARM_REG_D0 + i) for i in range(32))
            fpscr = u.reg_read(UA.UC_ARM_REG_FPSCR) & FPSCR_MASK
        return State(regs, cpsr & 0xF0000000, bytes(u.mem_read(DATA, DATA_SIZE)), (), cpsr >> 27 & 1, cpsr >> 16 & 0xF, d, fpscr)

    def run_a64(self, block, st, upper_ok=False, guest=()):
        u = self.a64
        u.mem_write(A32_CODE, b''.join(struct.pack('<I', w) for w in guest) or bytes(4))
        u.mem_write(HOST, block.code)
        u.ctl_remove_cache(HOST, HOST + 0x80000)
        u.mem_write(DATA, st.mem)
        u.mem_write(CTX, bytes(0x1000))
        u.mem_write(CTX + C.Q, struct.pack('<II', st.q, st.ge))
        u.mem_write(CTX + C.FPSCR, struct.pack('<I', st.fpscr))
        if st.d: u.mem_write(CTX + C.VFP, struct.pack('<32Q', *st.d))
        u.reg_write(U64.UC_ARM64_REG_FPCR, st.fpscr & 0x07C00000)   # what the host's entry does from Ctx.fpscr
        for i, v in enumerate(st.regs): u.reg_write(U64.UC_ARM64_REG_X0 + i, v)
        for r in (15, 16, 17, 22, 23, 24): u.reg_write(U64.UC_ARM64_REG_X0 + r, 0xDEADBEEF_DEADBEEF)
        u.reg_write(U64.UC_ARM64_REG_X28, CTX)
        u.reg_write(U64.UC_ARM64_REG_X27, TABLE)
        u.reg_write(U64.UC_ARM64_REG_X26, A32_CODE)
        u.reg_write(U64.UC_ARM64_REG_NZCV, st.nzcv)
        u.emu_start(HOST, STUB, count=100000)
        x = [u.reg_read(U64.UC_ARM64_REG_X0 + i) for i in range(15)]
        if not upper_ok:
            for i, v in enumerate(x):
                if v >> 32: raise AssertionError(f'x{i} upper half not zero: {v:#x}')
        reason, arg, nxt = struct.unpack('<III', bytes(u.mem_read(CTX + C.EXIT_REASON, 12)))
        q, ge = struct.unpack('<II', bytes(u.mem_read(CTX + C.Q, 8)))
        d, fpscr = (), 0
        if st.d:
            d = struct.unpack('<32Q', bytes(u.mem_read(CTX + C.VFP, 256)))
            fpscr = struct.unpack('<I', bytes(u.mem_read(CTX + C.FPSCR, 4)))[0] & FPSCR_MASK
        return State(tuple(v & 0xFFFFFFFF for v in x), u.reg_read(U64.UC_ARM64_REG_NZCV) & 0xF0000000,
                     bytes(u.mem_read(DATA, DATA_SIZE)), (reason, arg, nxt), q, ge, d, fpscr)


def translate(words):
    from a32.translate import translate_block
    return translate_block(words, A32_CODE, HOST, STUB, lambda g: None)


def same(runner, words, st):
    """(A32 result, A64 result) with the exit dropped, for assertEqual"""
    want = runner.run_a32(words, st)
    got = runner.run_a64(translate(words), st, guest=words)   # the guest words too: literal loads read them
    return want, got._replace(exit=())
