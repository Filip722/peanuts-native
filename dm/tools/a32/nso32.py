"""A loaded 32-bit (AArch32) module image: its MOD0, Elf32 dynamic section, symbols, REL relocations, init array and the
.ARM.exidx table MOD0 points to (the slot 64-bit modules use for eh_frame_hdr), plus the NPDM's META flags.
Standard library only: this runs in the phone's Prepare."""
import struct
from typing import NamedTuple

DT_NULL, DT_PLTRELSZ, DT_HASH, DT_STRTAB, DT_SYMTAB, DT_INIT, DT_FINI = 0, 2, 4, 5, 6, 12, 13
DT_REL, DT_RELSZ, DT_JMPREL, DT_INIT_ARRAY, DT_INIT_ARRAYSZ = 17, 18, 23, 25, 27


class Sym32(NamedTuple):
    name: str
    value: int
    defined: bool
    is_func: bool


class Reloc32(NamedTuple):
    offset: int
    type: int
    sym: int


class Module32(NamedTuple):
    dynamic: dict          # tag -> first value
    symbols: list          # Sym32, without the null symbol 0 (so symbol index i is symbols[i - 1])
    relocs: list           # Reloc32: DT_REL then DT_JMPREL
    exidx: tuple           # (start, end) offsets from MOD0, or None
    exidx_functions: list  # the function start of every exidx entry
    init_array: list       # DT_INIT_ARRAY entries as stored (before relocation: module offsets)


def _u32(img, at): return struct.unpack_from('<I', img, at)[0]


def read_module32(img):
    mod0 = _u32(img, 4)
    if img[mod0:mod0 + 4] != b'MOD0': raise ValueError(f'no MOD0 at {mod0:#x}')
    rel = struct.unpack_from('<6i', img, mod0 + 4)
    dyn_at = mod0 + rel[0]
    eh_lo, eh_hi = mod0 + rel[3], mod0 + rel[4]
    dynamic, at = {}, dyn_at
    while True:
        tag, val = struct.unpack_from('<II', img, at); at += 8
        if tag == DT_NULL: break
        dynamic.setdefault(tag, val)
    symbols = []
    if DT_SYMTAB in dynamic:
        nsym = _u32(img, dynamic[DT_HASH] + 4) if DT_HASH in dynamic else (dynamic[DT_STRTAB] - dynamic[DT_SYMTAB]) // 16
        strtab = dynamic[DT_STRTAB]
        for k in range(1, nsym):
            name, value, _size, info, _other, shndx = struct.unpack_from('<IIIBBH', img, dynamic[DT_SYMTAB] + 16 * k)
            end = img.index(b'\0', strtab + name)
            symbols.append(Sym32(img[strtab + name:end].decode('utf-8', 'replace'), value, shndx != 0, info & 0xF == 2))
    relocs = []
    for tab, size in ((DT_REL, DT_RELSZ), (DT_JMPREL, DT_PLTRELSZ)):
        if tab in dynamic:
            for o in range(dynamic[tab], dynamic[tab] + dynamic.get(size, 0), 8):
                off, info = struct.unpack_from('<II', img, o)
                relocs.append(Reloc32(off, info & 0xFF, info >> 8))
    exidx = (eh_lo, eh_hi) if eh_hi > eh_lo else None
    fns = []
    if exidx:
        for e in range(eh_lo, eh_hi - 7, 8):
            p = _u32(img, e) & 0x7FFFFFFF
            if p & 0x40000000: p -= 0x80000000   # prel31: sign-extend
            fns.append((e + p) & 0xFFFFFFFF)
    ia = [_u32(img, dynamic[DT_INIT_ARRAY] + 4 * i) for i in range(dynamic.get(DT_INIT_ARRAYSZ, 0) // 4)] if DT_INIT_ARRAY in dynamic else []
    return Module32(dynamic, symbols, relocs, exidx, fns, ia)


class NpdmInfo(NamedTuple):
    is64: bool
    as_type: int               # Horizon address space type (flags bits 1-3): 0 32-bit, 1 36-bit, 2 32-bit without the reserved map, 3 39-bit
    system_resource_size: int
    main_stack: int


def npdm_info(b):
    if b[:4] != b'META': raise ValueError('not an NPDM (no META)')
    flags = b[0xC]
    return NpdmInfo(bool(flags & 1), flags >> 1 & 7, _u32(b, 0x14), _u32(b, 0x1C))
