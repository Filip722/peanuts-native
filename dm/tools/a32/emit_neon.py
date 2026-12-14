"""NEON (Advanced SIMD). Operands come from Ctx.vfp (D register n at VFP + 8n; Q register n = D 2n:2n+1) into v16-v23,
the A64 vector instruction runs, the result goes back. Structure loads and stores are element loops in integer
registers, as A32 defines them (no alignment checks). Float vector ops run under the A32 "standard FPSCR value" (see
_standard_fpcr)."""
from . import a64 as A
from . import ctx as C
from .regmap import W15, W16, W17, W22, ZR
from .translate import emitter

V0, V1, V2, V3, T0, T1, V6, V7 = 16, 17, 18, 19, 20, 21, 22, 23


def dreg(f, low, high): return f[high] << 4 | f[low]
def doff(r): return C.VFP + 8 * r


def vload(t, Q, host, r): t.emit(A.fldst('ldr', 'q' if Q else 'd', host, 28, doff(r)))
def vstore(t, Q, host, r): t.emit(A.fldst('str', 'q' if Q else 'd', host, 28, doff(r)))


def regs3(t, need=('d', 'n', 'm')):
    """D register numbers of the named operands; None (after an UNDEF exit) when a Q form names an odd one"""
    f = t.f
    Q = f.get('Q', 0)
    hi = {'d': 'D', 'n': 'N', 'm': 'M'}
    out = [dreg(f, x, hi[x]) for x in need]
    if Q and any(r & 1 for r in out):
        t.undef()
        return None
    return out


@emitter('asimd_VAND_reg', 'asimd_VBIC_reg', 'asimd_VORR_reg', 'asimd_VORN_reg', 'asimd_VEOR_reg', 'asimd_VBSL',
         'asimd_VBIT', 'asimd_VBIF')
def bitwise(t):
    rr = regs3(t)
    if rr is None: return
    d, n, m = rr
    Q, op = t.f['Q'], t.insn.name[6:].replace('_reg', '').lower()[1:]
    if op in ('bsl', 'bit', 'bif'): vload(t, Q, V0, d)
    vload(t, Q, V1, n); vload(t, Q, V2, m)
    t.emit(A.vlogic(op, Q, V0, V1, V2))
    vstore(t, Q, V0, d)


@emitter('asimd_VMVN_reg')
def vmvn(t):
    rr = regs3(t, ('d', 'm'))
    if rr is None or t.f['z']: return t.undef() if rr is not None else None
    d, m = rr
    vload(t, t.f['Q'], V1, m)
    t.emit(A.vnot(t.f['Q'], V0, V1))
    vstore(t, t.f['Q'], V0, d)


@emitter('asimd_VSWP')
def vswp(t):
    rr = regs3(t, ('d', 'm'))
    if rr is None: return
    d, m = rr
    Q = t.f['Q']
    vload(t, Q, V0, d); vload(t, Q, V1, m)
    vstore(t, Q, V1, d); vstore(t, Q, V0, m)


@emitter('asimd_VZIP', 'asimd_VUZP', 'asimd_VTRN')
def permute(t):
    rr = regs3(t, ('d', 'm'))
    if rr is None: return
    d, m = rr
    Q, z, name = t.f['Q'], t.f['z'], t.insn.name[6:].lower()
    if z == 3 or (name != 'vtrn' and not Q and z == 2): return t.undef()
    op = name[1:]
    vload(t, Q, V1, d); vload(t, Q, V2, m)
    t.emit(A.vperm(op + '1', Q, z, V0, V1, V2), A.vperm(op + '2', Q, z, V3, V1, V2))
    vstore(t, Q, V0, d); vstore(t, Q, V3, m)


@emitter('asimd_VEXT')
def vext(t):
    rr = regs3(t)
    if rr is None: return
    d, n, m = rr
    Q, imm = t.f['Q'], t.f['i']
    if not Q and imm > 7: return t.undef()
    vload(t, Q, V1, n); vload(t, Q, V2, m)
    t.emit(A.vext(Q, V0, V1, V2, imm))
    vstore(t, Q, V0, d)


@emitter('asimd_VREV')
def vrev(t):
    rr = regs3(t, ('d', 'm'))
    if rr is None: return
    d, m = rr
    Q, z, o = t.f['Q'], t.f['z'], t.f['o']
    if o + z >= 3: return t.undef()
    vload(t, Q, V1, m)
    t.emit(A.vrev((64, 32, 16)[o], Q, z, V0, V1))
    vstore(t, Q, V0, d)


@emitter('asimd_VDUP_scalar')
def vdup_scalar(t):
    f = t.f
    Q, i = f['Q'], f['i']
    d, m = dreg(f, 'd', 'D'), dreg(f, 'm', 'M')
    if Q and d & 1: return t.undef()
    size = 0 if i & 1 else 1 if i & 2 else 2 if i & 4 else None
    if size is None: return t.undef()
    vload(t, 0, V1, m)
    t.emit(A.dup_elem(Q, size, V0, V1, i >> (size + 1)))
    vstore(t, Q, V0, d)


@emitter('asimd_VTBL', 'asimd_VTBX')
def vtbl(t):
    f = t.f
    d, n, m, length = dreg(f, 'd', 'D'), dreg(f, 'n', 'N'), dreg(f, 'm', 'M'), f['z'] + 1
    if n + length > 32: return t.undef()
    tbx = t.insn.name == 'asimd_VTBX'
    # the table: d[n..n+length-1] packed into v20 (and v21); a 1- or 3-register table leaves zeros above it
    t.emit(A.add_imm(W16, 28, doff(n), sf=1))
    if length >= 2: t.emit(A.fldst('ldr', 'q', T0, W16))
    else: t.emit(A.fldst('ldr', 'd', T0, W16))
    if length == 3: t.emit(A.fldst('ldr', 'd', T1, 28, doff(n + 2)))
    if length == 4: t.emit(A.add_imm(W16, 28, doff(n + 2), sf=1), A.fldst('ldr', 'q', T1, W16))
    vload(t, 0, V1, m)
    # indexes at or past the table's 8 * length bytes become 0xFF: out of range for A64 as well, so tbl gives 0 and
    # tbx keeps the destination byte, as A32 does
    t.emit(A.movi8(0, V6, 8 * length), A.cmhs(0, 0, V7, V1, V6), A.vlogic('orr', 0, V1, V1, V7))
    if tbx: vload(t, 0, V0, d)
    t.emit(A.tbl(0, V0, T0, 1 if length <= 2 else 2, V1, tbx=tbx))
    vstore(t, 0, V0, d)


def _const64(t, reg, v):
    """x<reg> = v (movz + movk for each non-zero 16-bit part)"""
    t.emit(A.movz(reg, v & 0xFFFF, 0, sf=1))
    for s in (16, 32, 48):
        if v >> s & 0xFFFF: t.emit(A.movk(reg, v >> s & 0xFFFF, s, sf=1))


def expand_imm(op, cmode, imm8):
    """AdvSIMDExpandImm"""
    def rep(v, bits): return sum(v << (bits * i) for i in range(64 // bits))
    c = cmode >> 1
    if c == 0: return rep(imm8, 32)
    if c == 1: return rep(imm8 << 8, 32)
    if c == 2: return rep(imm8 << 16, 32)
    if c == 3: return rep(imm8 << 24, 32)
    if c == 4: return rep(imm8, 16)
    if c == 5: return rep(imm8 << 8, 16)
    if c == 6: return rep((imm8 << 8 | 0xFF) if not cmode & 1 else (imm8 << 16 | 0xFFFF), 32)
    if not cmode & 1 and not op: return rep(imm8, 8)
    if not cmode & 1: return sum(0xFF << (8 * i) for i in range(8) if imm8 >> i & 1)
    v = (imm8 >> 7) << 31 | (0x3E000000 if imm8 >> 6 & 1 else 0x40000000) | (imm8 & 0x3F) << 19
    return rep(v, 32)


MOV_IMM_KIND = {}
for _k in (0b00000, 0b00100, 0b01000, 0b01100, 0b10000, 0b10100, 0b11000, 0b11010, 0b11100, 0b11101, 0b11110): MOV_IMM_KIND[_k] = 'mov'
for _k in (0b00001, 0b00101, 0b01001, 0b01101, 0b10001, 0b10101, 0b11001, 0b11011): MOV_IMM_KIND[_k] = 'mvn'
for _k in (0b00010, 0b00110, 0b01010, 0b01110, 0b10010, 0b10110): MOV_IMM_KIND[_k] = 'orr'
for _k in (0b00011, 0b00111, 0b01011, 0b01111, 0b10011, 0b10111): MOV_IMM_KIND[_k] = 'bic'


@emitter('asimd_VMOV_imm')
def vmov_imm(t):
    f = t.f
    Q, d = f['Q'], dreg(f, 'V', 'D')
    if Q and d & 1: return t.undef()
    imm8 = f['a'] << 7 | f['b'] << 6 | f['c'] << 5 | f['d'] << 4 | f['e'] << 3 | f['f'] << 2 | f['g'] << 1 | f['h']
    kind = MOV_IMM_KIND.get(f['m'] << 1 | f['o'])
    if kind is None: return t.undef()
    v = expand_imm(f['o'], f['m'], imm8)
    if kind in ('mvn', 'bic'): v ^= (1 << 64) - 1
    _const64(t, W16, v)
    for k in range(1 + Q):
        at = doff(d + k)
        if kind in ('orr', 'bic'):
            t.emit(A.ldst_imm('ldrx', W17, 28, at),
                   (A.orr_reg if kind == 'orr' else A.and_reg)(W17, W17, W16, sf=1),
                   A.ldst_imm('strx', W17, 28, at))
        else: t.emit(A.ldst_imm('strx', W16, 28, at))


# --- structure loads and stores

LDST = {1: ('ldrb', 'strb'), 2: ('ldrh', 'strh'), 4: ('ldr', 'str'), 8: ('ldrx', 'strx')}

TYPES = {0b0111: (1, 1, 0), 0b1010: (1, 2, 0), 0b0110: (1, 3, 0), 0b0010: (1, 4, 0), 0b1000: (2, 1, 1),
         0b1001: (2, 1, 2), 0b0011: (2, 2, 2), 0b0100: (3, 1, 1), 0b0101: (3, 1, 2), 0b0000: (4, 1, 1), 0b0001: (4, 1, 2)}


def _type_ok(typ, size, align):
    if typ in (0b0111, 0b0110): return not align & 2
    if typ == 0b1010: return align != 3
    if typ in (0b1000, 0b1001): return size != 3 and align != 3
    if typ == 0b0011: return size != 3
    if typ in (0b0100, 0b0101): return size != 3 and not align & 2
    if typ in (0b0000, 0b0001): return size != 3
    return typ == 0b0010


def _writeback(t, n, m, total):
    if m == 15: return
    if m == 13: t.emit(A.add_imm(n, n, total))
    else: t.emit(A.add_reg(n, n, m))


def _element(t, load, ebytes, mem_off, reg, lane):
    ld, st = LDST[ebytes]
    at = doff(reg) + lane * ebytes
    if load: t.emit(A.ldst_imm(ld, W17, W16, mem_off), A.ldst_imm(st, W17, 28, at))
    else: t.emit(A.ldst_imm(ld, W17, 28, at), A.ldst_imm(st, W17, W16, mem_off))


@emitter('v8_VLD_multiple', 'v8_VST_multiple')
def vldst_multiple(t):
    f = t.f
    load = t.insn.name == 'v8_VLD_multiple'
    d, n, m, size, typ = dreg(f, 'd', 'D'), f['n'], f['m'], f['z'], f['x']
    if typ not in TYPES or not _type_ok(typ, size, f['a']): return t.undef()
    nelem, regs, inc = TYPES[typ]
    if n == 15 or d + inc * (nelem - 1) + regs > 32: return t.undef()
    ebytes = 1 << size
    t.emit(A.mov_reg(W16, n))
    if nelem == 1:   # VLD1/VST1: the registers are contiguous in memory too
        for r in range(regs): _element(t, load, 8, 8 * r, d + r, 0)
    else:
        off = 0
        for r in range(regs):
            for e in range(8 // ebytes):
                for i in range(nelem):
                    _element(t, load, ebytes, off, d + i * inc + r, e)
                    off += ebytes
    _writeback(t, n, m, 8 * nelem * regs)


@emitter('v8_VLD_single', 'v8_VST_single')
def vldst_single(t):
    f = t.f
    load = t.insn.name == 'v8_VLD_single'
    d, n, m, sz, nelem, ia = dreg(f, 'd', 'D'), f['n'], f['m'], f['z'], f['N'] + 1, f['a']
    if sz == 3 or (nelem == 1 and ia >> sz & 1): return t.undef()
    ebytes = 1 << sz
    index = ia >> (sz + 1)
    inc = 2 if sz and ia >> sz & 1 else 1
    a = ia & ((1 << sz) - 1) if sz else ia & 1
    if (nelem == 1 and inc == 2) or (nelem == 1 and sz == 2 and a not in (0, 3)) or (nelem == 2 and a & 2) \
            or (nelem == 3 and a) or (nelem == 4 and a == 3):
        return t.undef()
    if n == 15 or d + inc * (nelem - 1) >= 32: return t.undef()
    t.emit(A.mov_reg(W16, n))
    for i in range(nelem): _element(t, load, ebytes, i * ebytes, d + i * inc, index)
    _writeback(t, n, m, nelem * ebytes)


@emitter('v8_VLD_all_lanes')
def vld_all_lanes(t):
    f = t.f
    d, n, m, sz, nelem, T, a = dreg(f, 'd', 'D'), f['n'] >> 2, f['m'], f['z'], (f['n'] & 3) + 1, f['T'], f['a']
    if (nelem == 1 and (sz == 3 or (sz == 0 and a))) or (nelem == 2 and sz == 3) or (nelem == 3 and (sz == 3 or a)) \
            or (nelem == 4 and sz == 3 and not a):
        return t.undef()
    ebytes = 4 if sz == 3 else 1 << sz
    inc = 2 if T else 1
    regs = inc if nelem == 1 else 1
    if n == 15 or d + inc * (nelem - 1) + regs > 32: return t.undef()
    t.emit(A.mov_reg(W16, n))
    for i in range(nelem):
        t.emit(A.ldst_imm(LDST[ebytes][0], W17, W16, i * ebytes))
        bits = 8 * ebytes
        while bits < 64:   # replicate the element across 64 bits
            t.emit(A.orr_reg(W17, W17, W17, 'lsl', bits, sf=1))
            bits *= 2
        for r in range(regs): t.emit(A.ldst_imm('strx', W17, 28, doff(d + i * inc + r)))
    _writeback(t, n, m, nelem * ebytes)
