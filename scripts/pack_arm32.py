"""Opt-in ARM32 code pack for Android. Never emit an ARM64 launch manifest."""
import ctypes as C
import hashlib
import os
from pathlib import Path
import re
import struct
import sys
import tempfile

import pack_dump

MAGIC = b'PNA32PK\0'
FORMAT, RUNTIME_ABI = 1, 1
HEADER = struct.Struct('<8sIIIIQI32s')  # magic, format, ABI, count, version, title, NPDM length, encoder
MODULE = struct.Struct('<16s16s7I')  # name, build ID, NSO length, base, image, text, code, lowered, fallback
PAGE = 16384
OUTPUT_LIMIT = 256 << 20
FILENAME = 'arm32.pack'
PIN = struct.Struct('<QI32s32s')  # title, version, encoder revision, whole-file SHA-256


class Error(Exception):
    pass


class Input(C.Structure):
    _fields_ = [('file', C.c_char_p), ('length', C.c_size_t), ('base', C.c_uint32)]


class Code(C.Structure):
    _fields_ = [(name, C.c_uint32) for name in ('base', 'start', 'text', 'size', 'lowered', 'fallback')] + [
        ('code', C.c_void_p), ('index', C.c_void_p)]


def native():
    # Only load the installed Android library or an explicit host build. No paths from game metadata.
    path = 'libpna32pack.so' if sys.platform == 'android' else os.environ.get('PN_A32_PACK_LIB')
    if not path or (sys.platform != 'android' and not Path(path).is_absolute()):
        raise Error('set PN_A32_PACK_LIB to the absolute path of the experimental ARM32 packer library')
    lib = C.CDLL(path)
    ptr, size, u32 = C.c_void_p, C.c_size_t, C.c_uint32
    def bind(name, result, *args):
        f = getattr(lib, name)
        f.restype, f.argtypes = result, args
    try:
        bind('pn_a32_pack_v1', C.c_char_p)
        bind('a32_load_nso', C.c_char_p, C.POINTER(Input), size, C.c_char_p, size, ptr, size, C.POINTER(ptr))
        bind('a32_translate', C.c_char_p, ptr, size, C.POINTER(ptr))
        bind('a32_code', C.POINTER(Code), ptr, size)
        bind('a32_index_valid', C.c_int, C.c_char_p, size, u32, u32)
        bind('a32_translation_free', None, ptr)
        bind('a32_free', None, ptr)
    except AttributeError as exc:
        raise Error('incompatible ARM32 packer library') from exc
    stamp = lib.pn_a32_pack_v1()
    if not stamp or not re.fullmatch(b'[0-9a-f]{64}', stamp):
        raise Error('invalid ARM32 packer revision')
    return lib, bytes.fromhex(stamp.decode())


def sources(folder, version, revision):
    title, versions, _ = pack_dump.scan(folder)
    version = max(versions, default=0) if version is None else version
    if not 0 <= version <= 0xffffffff or (version and version not in versions):
        raise Error('requested update is missing')
    exe = pack_dump.version_part(folder, versions, version, 'exefs')
    meta = (exe / 'main.npdm').read_bytes()
    if len(meta) < 128 or len(meta) > 1 << 20 or meta[:4] != b'META' or meta[12] & 0x0b:
        raise Error('ARM32 packing requires a 32-bit process NPDM')
    off, length = struct.unpack_from('<II', meta, 0x70)
    if (length < 24 or off + length > len(meta) or meta[off:off+4] != b'ACI0'
            or struct.unpack_from('<Q', meta, off + 16)[0] != title):
        raise Error('ARM32 program ID does not match the selected title')

    available = {p.name for p in exe.iterdir() if p.is_file()}
    if not {'main', 'sdk'} <= available or any(n.startswith('subsdk') and not re.fullmatch('subsdk[0-9]', n)
                                              for n in available):
        raise Error('expected main, optional subsdk0 through subsdk9, and sdk')
    names = ['main', *sorted(n for n in available if n.startswith('subsdk')), 'sdk']
    header = HEADER.pack(MAGIC, FORMAT, RUNTIME_ABI, len(names), version, title, len(meta), revision)
    key = hashlib.sha256(header)
    key.update(hashlib.sha256(meta).digest())
    base = 0x00400000
    modules = []
    for name in names:
        path = exe / name
        if path.stat().st_size > 128 << 20:
            raise Error(f'{name} exceeds the ARM32 input limit')
        raw = path.read_bytes()
        if len(raw) < 256 or raw[:4] != b'NSO0':
            raise Error(f'{name} is not an NSO')
        text = struct.unpack_from('<I', raw, 0x18)[0]
        va, data, bss = struct.unpack_from('<III', raw, 0x34)
        image = (va + data + bss + PAGE - 1) & -PAGE
        if not text or text % 4 or text > image or base + image > 0x08000000:
            raise Error(f'{name} does not fit the ARM32 module window')
        fields = (name.encode().ljust(16, b'\0'), raw[64:80], len(raw), base, image, text)
        key.update(MODULE.pack(*fields, 0, 0, 0))
        key.update(hashlib.sha256(raw).digest())
        modules.append((fields, raw))
        base += (image + 65535) & -65536
    return header + key.digest(), meta, modules


def write_pack(stream, lib, prefix, meta, modules):
    inputs = (Input * len(modules))(*(Input(raw, len(raw), fields[3]) for fields, raw in modules))
    loaded, translated = C.c_void_p(), C.c_void_p()
    try:
        error = lib.a32_load_nso(inputs, len(inputs), meta, len(meta), None, 0, C.byref(loaded))
        if not error:
            error = lib.a32_translate(loaded, OUTPUT_LIMIT, C.byref(translated))
        if error:
            raise Error(error.decode())
        digest = hashlib.sha256()
        def add(data):
            stream.write(data)
            digest.update(data)

        add(prefix)
        add(meta)
        for i, (fields, raw) in enumerate(modules):
            c = lib.a32_code(translated, i).contents
            if c.start or (c.base, c.text) != (fields[3], fields[5]):
                raise Error('translated layout mismatch')
            add(MODULE.pack(*fields, c.size, c.lowered, c.fallback))
            add(raw)
            add((C.c_ubyte * (16 + c.text)).from_address(c.index))
            add(bytes(-stream.tell() % PAGE))
            add((C.c_ubyte * c.size).from_address(c.code))
        add(digest.digest())  # include the checksum trailer in the independent launch digest
        stream.flush()
        os.fsync(stream.fileno())
        return digest.digest()
    finally:
        lib.a32_translation_free(translated)
        lib.a32_free(loaded)


def valid(path, lib, prefix, meta, modules, *, expected=None):
    """Check the complete input set and output before reusing or publishing it."""
    if not path.is_file() or path.is_symlink():
        return False
    with path.open('rb') as f:
        digest = hashlib.sha256()
        def take(size):
            data = f.read(size)
            digest.update(data)
            return data

        if take(len(prefix)) != prefix or take(len(meta)) != meta:
            return False
        remaining = OUTPUT_LIMIT
        for fields, raw in modules:
            record = take(MODULE.size)
            if len(record) != MODULE.size:
                return False
            row = MODULE.unpack(record)
            size, lowered, fallback = row[-3:]
            text = fields[5]
            remaining -= size + 16 + text
            if (row[:6] != fields or not size or size > 128 << 20 or size % PAGE or remaining < 0
                    or lowered + fallback != text // 4 or take(len(raw)) != raw):
                return False
            index = take(16 + text)
            if not lib.a32_index_valid(index, len(index), text, size):
                return False
            padding = -f.tell() % PAGE
            if take(padding) != bytes(padding):
                return False
            while size:
                chunk = min(size, 1 << 20)
                if len(take(chunk)) != chunk:
                    return False
                size -= chunk
        trailer = f.read(33)
        if trailer != digest.digest():
            return False
        digest.update(trailer)
        return expected is None or digest.digest() == expected


def pack(args, repo, *, pin_sink=None):
    """A trusted caller can request a fresh pin in memory. Never enroll a reused cache."""
    if pin_sink is not None and args.keep_code:
        raise Error('a trusted ARM32 pin requires fresh translation')
    if not args.out:
        raise Error('specify --out for a dedicated experimental ARM32 code directory')
    if (args.program or args.modules is not None or args.mod_exefs or args.mod_patches or args.mod_nro
            or args.shader_cache or args.shader_pkg or args.shader_python or (args.keep_code and args.code_only)):
        raise Error('ARM32 supports only unmodified program 0 code and one cache mode')
    folder, out = args.game.resolve(), args.out.resolve()
    if out.is_relative_to(repo) or out.is_relative_to(folder):
        raise Error('choose an ARM32 output outside the repository and the dump')
    path = out / FILENAME
    if path.is_symlink() or (out.exists() and any(p.name != FILENAME and not p.name.startswith('.arm32-')
                                                 for p in out.iterdir())):
        raise Error('use a separate ARM32 code directory without other pack files')
    lib, revision = native()
    inputs = sources(folder, args.version, revision)
    if pin_sink is None and valid(path, lib, *inputs):
        return 'reused', path
    if args.keep_code:
        raise Error('ARM32 cache missing, stale or damaged, rerun without --keep-code')
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.arm32-', dir=out) as tmp:
        staged = Path(tmp) / FILENAME
        with staged.open('xb') as stream:
            digest = write_pack(stream, lib, *inputs)
        if not valid(staged, lib, *inputs, expected=digest):
            raise Error('ARM32 pack failed verification')
        os.replace(staged, path)
    if pin_sink is not None:
        _, _, _, _, version, title, _, encoder = HEADER.unpack_from(inputs[0])
        pin_sink(PIN.pack(title, version, encoder, digest))
    return 'built', path
