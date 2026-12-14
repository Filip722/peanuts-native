"""Which words of a 32-bit module's text are A32 code: seeds from the module itself (its first word, DT_INIT/DT_FINI, the
init and fini arrays, defined function symbols, every relocation whose target is in text, every .ARM.exidx function
start), then recursive descent: direct branches and calls, fall-through, and the two A32 jump-table forms bounded by the
cmp before them (`ldr pc, [pc, rX, lsl #2]` + a table of addresses, `add pc, pc, rX, lsl #2` + a table of branches).
Literal pools after a return or an unconditional branch are never walked. An odd target is Thumb: reported, never
translated. Standard library only: this runs in the phone's Prepare."""
import struct
from typing import NamedTuple

from .decode import decode_any

R_ARM_ABS32, R_ARM_GLOB_DAT, R_ARM_JUMP_SLOT, R_ARM_RELATIVE = 2, 21, 22, 23
DT_INIT, DT_FINI, DT_INIT_ARRAY, DT_FINI_ARRAY, DT_INIT_ARRAYSZ, DT_FINI_ARRAYSZ = 12, 13, 25, 26, 27, 28
COND_AL, COND_CC, COND_HI, COND_LS, COND_CS = 14, 3, 8, 9, 2
BOUND_LOOKBACK = 4   # instructions searched before a table jump for its cmp


class Report(NamedTuple):
    reached: set        # every word address walked as A32 code
    thumb: set          # odd (Thumb) targets found: not translated
    unbounded: list     # table-jump sites whose bound was not found (their cases reach the host's lookup at run time)
    undecoded: list     # addresses where a walk met a word no A32 pattern takes (the walk stops there)
    seeds: int


def _u32(img, at): return struct.unpack_from('<I', img, at)[0]


def _sext(v, bits): return v - (1 << bits) if v >> (bits - 1) & 1 else v


def _rot_imm(f): r = 2 * f['r']; v = f['v']; return (v >> r | v << (32 - r)) & 0xFFFFFFFF if r else v


def seeds(mod, img, lo, hi):
    out = [lo]
    d = mod.dynamic
    out += [d[t] for t in (DT_INIT, DT_FINI) if t in d]
    for arr, size in ((DT_INIT_ARRAY, DT_INIT_ARRAYSZ), (DT_FINI_ARRAY, DT_FINI_ARRAYSZ)):
        if arr in d: out += [_u32(img, d[arr] + 4 * i) for i in range(d.get(size, 0) // 4)]
    out += [s.value for s in mod.symbols if s.defined and s.is_func]
    for r in mod.relocs:
        if r.type == R_ARM_RELATIVE: out.append(_u32(img, r.offset))
        elif r.type in (R_ARM_ABS32, R_ARM_GLOB_DAT, R_ARM_JUMP_SLOT) and 0 < r.sym <= len(mod.symbols):
            s = mod.symbols[r.sym - 1]
            if s.defined: out.append(s.value + (_u32(img, r.offset) if r.type == R_ARM_ABS32 else 0))
    out += mod.exidx_functions
    return [v & 0xFFFFFFFF for v in out]


def _table_count(img, lo, pc, index, cond):
    """number of table entries a jump at pc indexed by r<index> under condition cond can take, from the cmp before it;
    None when not found"""
    for k in range(1, BOUND_LOOKBACK + 1):
        at = pc - 4 * k
        if at < lo: return None
        insn = decode_any(_u32(img, at))
        if insn is None: return None
        f = insn.fields
        if insn.name == 'arm_CMP_imm' and f['n'] == index:
            n = _rot_imm(f)
            if cond == COND_LS: return n + 1
            if cond == COND_CC: return n
            if cond == COND_AL:   # unconditional jump guarded by a b.hi / b.cs to the default between the cmp and it
                for j in range(1, k):
                    g = decode_any(_u32(img, pc - 4 * j))
                    if g and g.name == 'arm_B':
                        if g.fields['c'] == COND_HI: return n + 1
                        if g.fields['c'] == COND_CS: return n
            return None
        if f.get('d') == index or f.get('t') == index: return None   # the index register changed after any cmp
    return None


def discover_report(mod, img, text) -> Report:
    lo, size = text
    hi = lo + size
    reached, thumb, unbounded, undecoded = set(), set(), [], []
    work = []

    def target(v):
        if not lo <= v < hi: return
        if v & 1: thumb.add(v)
        elif v & 3 == 0 and v not in reached: work.append(v)

    s = seeds(mod, img, lo, hi)
    for v in s: target(v)
    while work:
        pc = work.pop()
        while lo <= pc < hi and pc not in reached:
            word = _u32(img, pc)
            insn = decode_any(word)
            if insn is None:
                undecoded.append(pc)
                break
            reached.add(pc)
            name, f = insn.name, insn.fields
            cond = f.get('c', COND_AL) if word >> 28 != 0xF else COND_AL
            falls = True
            if name in ('arm_B', 'arm_BL'):
                target(pc + 8 + _sext(f['v'] << 2, 26))
                falls = name == 'arm_BL' or cond != COND_AL
            elif name == 'arm_BLX_imm':
                target((pc + 8 + _sext(f['v'] << 2 | f['h'] << 1, 26)) | 1)
            elif name == 'arm_UDF':
                falls = False
            elif name.startswith('arm_') and name != 'arm_BLX_reg' and (
                    name in ('arm_BX', 'arm_BXJ') or f.get('d') == 15
                    or (name.startswith('arm_LDR') and f.get('t') == 15)
                    or (name.startswith('arm_LDM') and f.get('x', 0) >> 15 & 1)):
                falls = cond != COND_AL
                if name == 'arm_LDR_reg' and f['n'] == 15 and f['t'] == 15 and f['p'] and f['u'] and not f['w'] \
                        and f['r'] == 0 and f['v'] == 2:
                    count = _table_count(img, lo, pc, f['m'], cond)
                    if count is None: unbounded.append(pc)
                    else:
                        for i in range(count):
                            if pc + 8 + 4 * i + 4 <= hi: target(_u32(img, pc + 8 + 4 * i))
                elif name == 'arm_ADD_reg' and f['n'] == 15 and f['d'] == 15 and not f['S'] and f['r'] == 0 and f['v'] == 2:
                    count = _table_count(img, lo, pc, f['m'], cond)
                    if count is None: unbounded.append(pc)
                    else:
                        for i in range(count): target(pc + 8 + 4 * i)
            if not falls: break
            pc += 4
    return Report(reached, thumb, unbounded, undecoded, len(s))


def discover(mod, img, text) -> set:
    return discover_report(mod, img, text).reached
