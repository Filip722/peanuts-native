"""Horizon's AArch32 system-call convention: which 32-bit register (or register pair, low then high) carries each
value of the AArch64 convention the host's svc_dispatch takes (x0..x7 in, x0..x7 out).

The rows are checked against the game's own svc wrappers (check(), `python -m a32.svcabi <sdk module>`): the registers
a wrapper stores after the svc are the table's outputs, and every 64-bit argument a wrapper loads from its caller's stack
lands in the register pair the table names. dm/host/a32/a32_svcabi.h is generated from this file (c_header()).
"""
import struct
import sys
from typing import NamedTuple


class Row(NamedTuple):
    num: int
    name: str
    ins: dict    # AArch64 x index -> (low 32-bit register, high register or None)
    outs: dict   # same, for results; x0 (the Result) is always r0


def _r(*regs):   # x0.. -> plain registers (the same number), None to skip one
    return {i: (r, None) for i, r in enumerate(regs) if r is not None}


R0 = {0: (0, None)}
TABLE = {r.num: r for r in [
    Row(0x01, 'SetHeapSize', {1: (1, None)}, {**R0, 1: (1, None)}),
    Row(0x02, 'SetMemoryPermission', _r(0, 1, 2), R0),
    Row(0x03, 'SetMemoryAttribute', _r(0, 1, 2, 3), R0),
    Row(0x04, 'MapMemory', _r(0, 1, 2), R0),
    Row(0x05, 'UnmapMemory', _r(0, 1, 2), R0),
    Row(0x06, 'QueryMemory', {0: (0, None), 2: (2, None)}, {**R0, 1: (1, None)}),
    Row(0x07, 'ExitProcess', {}, R0),
    Row(0x08, 'CreateThread', {1: (1, None), 2: (2, None), 3: (3, None), 4: (0, None), 5: (4, None)}, {**R0, 1: (1, None)}),
    Row(0x09, 'StartThread', _r(0), R0),
    Row(0x0A, 'ExitThread', {}, R0),
    Row(0x0B, 'SleepThread', {0: (0, 1)}, R0),
    Row(0x0C, 'GetThreadPriority', {1: (1, None)}, {**R0, 1: (1, None)}),
    Row(0x0D, 'SetThreadPriority', _r(0, 1), R0),
    Row(0x0E, 'GetThreadCoreMask', {2: (2, None)}, {**R0, 1: (1, None), 2: (2, 3)}),
    Row(0x0F, 'SetThreadCoreMask', {0: (0, None), 1: (1, None), 2: (2, 3)}, R0),
    Row(0x10, 'GetCurrentProcessorNumber', {}, R0),
    Row(0x11, 'SignalEvent', _r(0), R0),
    Row(0x12, 'ClearEvent', _r(0), R0),
    Row(0x13, 'MapSharedMemory', _r(0, 1, 2, 3), R0),
    Row(0x14, 'UnmapSharedMemory', _r(0, 1, 2), R0),
    Row(0x15, 'CreateTransferMemory', _r(None, 1, 2, 3), {**R0, 1: (1, None)}),
    Row(0x16, 'CloseHandle', _r(0), R0),
    Row(0x17, 'ResetSignal', _r(0), R0),
    Row(0x18, 'WaitSynchronization', {1: (1, None), 2: (2, None), 3: (0, 3)}, {**R0, 1: (1, None)}),
    Row(0x19, 'CancelSynchronization', _r(0), R0),
    Row(0x1A, 'ArbitrateLock', _r(0, 1, 2), R0),
    Row(0x1B, 'ArbitrateUnlock', _r(0), R0),
    Row(0x1C, 'WaitProcessWideKeyAtomic', {0: (0, None), 1: (1, None), 2: (2, None), 3: (3, 4)}, R0),
    Row(0x1D, 'SignalProcessWideKey', _r(0, 1), R0),
    Row(0x1E, 'GetSystemTick', {}, {0: (0, 1)}),
    Row(0x1F, 'ConnectToNamedPort', {1: (1, None)}, {**R0, 1: (1, None)}),
    Row(0x21, 'SendSyncRequest', _r(0), R0),
    Row(0x22, 'SendSyncRequestWithUserBuffer', _r(0, 1, 2), R0),
    Row(0x23, 'SendAsyncRequestWithUserBuffer', _r(None, 1, 2, 3), {**R0, 1: (1, None)}),
    Row(0x25, 'GetThreadId', {1: (1, None)}, {**R0, 1: (1, 2)}),
    Row(0x26, 'Break', _r(0, 1, 2), R0),
    Row(0x27, 'OutputDebugString', _r(0, 1), R0),
    Row(0x28, 'ReturnFromException', _r(0), R0),
    Row(0x29, 'GetInfo', {1: (1, None), 2: (2, None), 3: (0, 3)}, {**R0, 1: (1, 2)}),
    Row(0x2A, 'FlushEntireDataCache', {}, R0),
    Row(0x2F, 'GetLastThreadInfo', {}, {**R0, **_r(None, 1, 2, 3, 4, 5, 6)}),
    Row(0x32, 'SetThreadActivity', _r(0, 1), R0),
    Row(0x33, 'GetThreadContext3', _r(0, 1), R0),
    Row(0x34, 'WaitForAddress', {0: (0, None), 1: (1, None), 2: (2, None), 3: (3, 4)}, R0),
    Row(0x35, 'SignalToAddress', _r(0, 1, 2, 3), R0),
    Row(0x36, 'SynchronizePreemptionState', {}, R0),
    Row(0x40, 'CreateSession', _r(None, None, 2, 3), {**R0, 1: (1, None), 2: (2, None)}),
    Row(0x41, 'AcceptSession', {1: (1, None)}, {**R0, 1: (1, None)}),
    Row(0x43, 'ReplyAndReceive', {1: (1, None), 2: (2, None), 3: (3, None), 4: (0, 4)}, {**R0, 1: (1, None)}),
    Row(0x44, 'ReplyAndReceiveWithUserBuffer', {1: (1, None), 2: (2, None), 3: (3, None), 4: (0, None), 5: (4, None), 6: (5, 6)},
        {**R0, 1: (1, None)}),
    Row(0x45, 'CreateEvent', {}, {**R0, 1: (1, None), 2: (2, None)}),
    Row(0x48, 'MapPhysicalMemoryUnsafe', _r(0, 1), R0),
    Row(0x49, 'UnmapPhysicalMemoryUnsafe', _r(0, 1), R0),
    Row(0x50, 'CreateSharedMemory', _r(None, 1, 2, 3), {**R0, 1: (1, None)}),
    Row(0x51, 'MapTransferMemory', _r(0, 1, 2, 3), R0),
    Row(0x52, 'UnmapTransferMemory', _r(0, 1, 2), R0),
    Row(0x53, 'CreateInterruptEvent', _r(None, 1, 2), {**R0, 1: (1, None)}),
    Row(0x5F, 'FlushProcessDataCache', {0: (0, None), 1: (2, 3), 2: (1, 4)}, R0),
    Row(0x70, 'CreatePort', {2: (2, None), 3: (3, None), 4: (0, None)}, {**R0, 1: (1, None), 2: (2, None)}),
    Row(0x72, 'ConnectToPort', {1: (1, None)}, {**R0, 1: (1, None)}),
]}


class Wrapper(NamedTuple):
    num: int
    at: int
    outs: list          # 32-bit registers the wrapper stores to memory after the svc, in order
    stack_pairs: list   # (low, high): registers loaded from adjacent caller-stack words before the svc
    stack_singles: list


def _u32(b, at): return struct.unpack_from('<I', b, at)[0]
def _is_svc(w): return w >> 28 == 0xE and (w >> 24) & 0xF == 0xF and (w & 0xFFFFFF) < 0x80
def _ldr_sp(w):   # ldr rt, [sp, #k] (offset, no writeback) -> (rt, k)
    if w >> 28 == 0xE and (w & 0x0F7F0000) == 0x051D0000 and (w >> 23) & 1: return (w >> 12) & 15, w & 0xFFF
def _str_reg(w):  # str rt, [rn, #k] with rn != sp -> rt
    if w >> 28 == 0xE and (w & 0x0F700000) == 0x05000000 and (w >> 16) & 15 != 13: return (w >> 12) & 15


BX_LR = 0xE12FFF1E


def wrappers(img, start, end):
    """the svc wrappers in img[start:end]: each svc with the instructions back to the previous bx lr and on to its own"""
    out, prev_end = [], start
    for at in range(start, end - 3, 4):
        w = _u32(img, at)
        if w == BX_LR: prev_end = at + 4; continue
        if not _is_svc(w): continue
        loads = [l for l in (_ldr_sp(_u32(img, a)) for a in range(max(prev_end, at - 32), at, 4)) if l]
        outs, a = [], at + 4
        while a < end and _u32(img, a) != BX_LR:
            r = _str_reg(_u32(img, a))
            if r is not None: outs.append(r)
            a += 4
        by_off = sorted(loads, key=lambda l: l[1])
        pairs, singles, i = [], [], 0
        while i < len(by_off):
            if i + 1 < len(by_off) and by_off[i + 1][1] == by_off[i][1] + 4 and _pairs_ok(by_off, i):
                pairs.append((by_off[i][0], by_off[i + 1][0])); i += 2
            else: singles.append(by_off[i][0]); i += 1
        out.append(Wrapper(w & 0xFFFFFF, at, outs, pairs, singles))
    return out


def _pairs_ok(by_off, i):   # a 64-bit stack argument is 8-aligned in the caller's frame: pair from even word slots
    base = by_off[0][1] % 8
    return (by_off[i][1] - base) % 8 == 0


def check(w, row=None):
    """differences between a wrapper and its table row (empty: they agree)"""
    row = row or TABLE.get(w.num)
    if row is None: return [f'svc {w.num:#x}: no table row']
    errs = []
    want_out = sorted({r for lo_hi in row.outs.values() for r in lo_hi if r not in (None, 0)})
    if sorted(set(w.outs)) != want_out: errs.append(f'svc {w.num:#x} {row.name}: wrapper stores {sorted(set(w.outs))}, table outputs {want_out}')
    ins = set(row.ins.values())
    for p in w.stack_pairs:   # adjacent stack words: one 64-bit argument, or two 32-bit ones (the wrapper cannot tell)
        if p not in ins and not {(p[0], None), (p[1], None)} <= ins: errs.append(f'svc {w.num:#x} {row.name}: 64-bit stack argument in r{p[0]}:r{p[1]}, not a table input pair')
    for s in w.stack_singles:
        if (s, None) not in ins: errs.append(f'svc {w.num:#x} {row.name}: stack argument in r{s}, not a table input')
    return errs


def c_header():
    def arr(d, half):
        return '{' + ', '.join(str(d[i][half] if i in d and d[i][half] is not None else -1) for i in range(8)) + '}'
    rows = '\n'.join(f'    {{0x{r.num:02X}, {arr(r.ins, 0)}, {arr(r.ins, 1)}, {arr(r.outs, 0)}, {arr(r.outs, 1)}}},   /* {r.name} */'
                     for r in TABLE.values())
    return f"""/* Generated by dm/tools/a32/svcabi.py (python -m a32.svcabi --c-header): do not edit.
   Horizon's AArch32 system-call convention: for each AArch64 register x0..x7 of the svc_dispatch convention, the
   32-bit register holding its low half and the one holding its high half (-1: none). */
#pragma once
#include <stdint.h>

typedef struct a32_svc_abi {{ uint8_t num; int8_t in_lo[8], in_hi[8], out_lo[8], out_hi[8]; }} a32_svc_abi;

static const a32_svc_abi a32_svc_abi_table[] = {{
{rows}
}};
"""


def main(argv):
    if argv[1:] == ['--c-header']: sys.stdout.write(c_header()); return 0
    sys.path.insert(0, __file__.rsplit('/a32/', 1)[0])
    import nso
    n = nso.read(argv[1]); img = n.image if hasattr(n, 'image') else n[0]
    text = n.segments[0] if hasattr(n, 'segments') else None
    lo, size = (text.offset, text.size) if hasattr(text, 'offset') else (text[0], text[1])
    ws = wrappers(img, lo, lo + size)
    bad = [e for w in ws for e in check(w)]
    seen = sorted({w.num for w in ws})
    print(f'{len(ws)} svc sites, {len(seen)} svcs: {" ".join(f"{n:#x}" for n in seen)}')
    for e in bad: print(e)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
