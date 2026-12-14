"""Tiny 32-bit NSO0 modules built in memory for the a32 tests: no game files. Layout: text at 0 (word 0 a branch over the
header, word 1 the MOD0 offset, MOD0 at 8, code from CODE), read-only data at 0x10000 (dynsym, dynstr, hash, REL table,
exidx), data at 0x20000 (dynamic, init_array). Uncompressed, so dm/tools/nso.py loads it as it is."""
import struct

CODE = 0x40
RO = 0x10000
DATA = 0x20000
DT_NULL, DT_HASH, DT_STRTAB, DT_SYMTAB, DT_STRSZ, DT_SYMENT, DT_INIT, DT_REL, DT_RELSZ, DT_RELENT = 0, 4, 5, 6, 10, 11, 12, 17, 18, 19
DT_INIT_ARRAY, DT_INIT_ARRAYSZ = 25, 27
R_ARM_ABS32, R_ARM_GLOB_DAT, R_ARM_JUMP_SLOT, R_ARM_RELATIVE = 2, 21, 22, 23


def words(*w): return b''.join(struct.pack('<I', x & 0xFFFFFFFF) for x in w)


def module(code_words, symbols=(), relocs=(), init_array=(), exidx=(), data_words=()):
    """code_words: A32 words placed at CODE. symbols: (name, value, is_func) defined in the module (value 0 = an import).
    relocs: (offset, type, symbol index). init_array: addresses. exidx: (function address, data word) pairs.
    data_words: words appended after the dynamic section and init_array (returned offset: data_at)."""
    text = bytearray(CODE)
    struct.pack_into('<II', text, 0, 0xEA000000 | ((CODE - 8) >> 2), 8)
    text += words(*code_words)
    text += bytes(-len(text) % 0x1000)
    # read-only data
    ro = bytearray()
    strtab = bytearray(b'\0')
    syms = bytearray(bytes(16))   # symbol 0 is the null symbol
    for name, value, is_func, *weak in symbols:   # a fourth item True: STB_WEAK
        off = len(strtab); strtab += name.encode() + b'\0'
        info = ((2 if weak and weak[0] else 1) << 4) | (2 if is_func else 1)   # STB_GLOBAL / STB_WEAK, STT_FUNC / STT_OBJECT
        syms += struct.pack('<IIIBBH', off, value, 0, info, 0, 1 if value else 0)
    nsym = len(syms) // 16
    symtab_at = RO + len(ro); ro += syms
    strtab_at = RO + len(ro); ro += strtab; ro += bytes(-len(ro) % 4)
    hash_at = RO + len(ro); ro += struct.pack('<II', 1, nsym) + struct.pack('<I', 0) + bytes(4 * nsym)
    rel_at = RO + len(ro)
    for off, typ, sym in relocs: ro += struct.pack('<II', off, sym << 8 | typ)
    rel_size = 8 * len(relocs)
    exidx_at = RO + len(ro)
    for fn, w in exidx:
        here = RO + len(ro)
        ro += struct.pack('<II', (fn - here) & 0x7FFFFFFF, w)
    exidx_end = RO + len(ro)
    ro += bytes(-len(ro) % 0x1000)
    # data
    tags = [(DT_HASH, hash_at), (DT_STRTAB, strtab_at), (DT_SYMTAB, symtab_at), (DT_STRSZ, len(strtab)), (DT_SYMENT, 16),
            (DT_REL, rel_at), (DT_RELSZ, rel_size), (DT_RELENT, 8)]
    if init_array: tags += [(DT_INIT_ARRAY, 0), (DT_INIT_ARRAYSZ, 4 * len(init_array))]   # address patched below
    dyn_len = 8 * (len(tags) + 1)
    ia_at = DATA + dyn_len
    tags = [(t, ia_at if t == DT_INIT_ARRAY else v) for t, v in tags]
    data = bytearray(b''.join(struct.pack('<II', t, v) for t, v in tags) + struct.pack('<II', DT_NULL, 0))
    data += words(*init_array)
    data_at = DATA + len(data)
    data += words(*data_words)
    data += bytes(-len(data) % 0x1000)
    bss_at = DATA + len(data)
    # MOD0: magic, then each field relative to MOD0 itself (at 8): dynamic, bss start, bss end, unwind start, unwind end, module object
    struct.pack_into('<4s6i', text, 8, b'MOD0', DATA - 8, bss_at - 8, bss_at - 8, exidx_at - 8, exidx_end - 8, bss_at - 8)
    return nso0(bytes(text), bytes(ro), bytes(data)), data_at


def nso0(text, ro, data):
    hdr = bytearray(0x100)
    hdr[0:4] = b'NSO0'
    at = 0x100
    for i, (seg, mem) in enumerate(((text, 0), (ro, RO), (data, DATA))):
        struct.pack_into('<III', hdr, 0x10 + 0x10 * i, at, mem, len(seg))
        struct.pack_into('<I', hdr, 0x60 + 4 * i, len(seg))
        at += len(seg)
    hdr[0x40:0x60] = bytes(range(32))   # build ID
    return bytes(hdr) + text + ro + data


def npdm(flags, system_resource_size=0, stack=0x100000):
    """A META header: flags at 0xC (bit 0: 64-bit, bits 1-3: address space type), system resource size at 0x14, main
    thread stack size at 0x1C"""
    b = bytearray(0x80)
    b[0:4] = b'META'
    b[0xC] = flags
    struct.pack_into('<I', b, 0x14, system_resource_size)
    struct.pack_into('<I', b, 0x1C, stack)
    return bytes(b)
