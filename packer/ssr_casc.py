# A range of one Blizzard CASC archive (jobs, casc_shaders).
# A reader of shader_split.py: shader_readers.py has the contract and the order.

import collections
import struct
import zlib

MAGICS = ()
JOB = 'CASC'


def jobs(ss, files, parts=64):
    """Blizzard's CASC as Diablo II: Resurrected ships it (casc.py: archives <chunk>-<archive>.data listed by text manifests, 8.4 GB in 1.0.34): the current build's files, by archive, in
    ranges of about equal stored length. → ([(archive path, rel, (JOB, ((file ID, archive, offset, stored, decoded, encoding), …))), …], the archives taken: they hold nothing a loose scan reads)"""
    import casc
    jobs, taken = [], set()
    for d in sorted({ss.os.path.dirname(p) for p, _ in files if ss.os.path.basename(p) == 'build_key.txt'}):
        if not casc.is_casc(d): continue
        rel_of = {p: r for p, r in files if ss.os.path.dirname(p) == d}
        try: es = casc.files(d)
        except casc.Error as e: print(f'[RED] {d}: {e}; its archives are scanned as loose files', flush=True); continue
        by = collections.defaultdict(list)
        for e in es: by[ss.os.path.join(d, e[1])].append(e)
        if lost := [a for a in by if a not in rel_of]: ss.red(f'{d}: the manifest names archive {ss.os.path.basename(lost[0])}, which the RomFS lacks')
        step = sum(e[3] for e in es) / parts
        for a in sorted(by):
            cur, size = [], 0
            for e in sorted(by[a], key=lambda e: e[2]):
                cur.append(e); size += e[3]
                if size >= step: jobs.append((a, rel_of[a], (JOB, tuple(cur)))); cur, size = [], 0
            if cur: jobs.append((a, rel_of[a], (JOB, tuple(cur))))
        taken |= {p for p in rel_of if p.endswith('.data')}
    return jobs, taken

def casc_shaders(ss, path, rel, ents, out):
    """A range of one CASC archive's files (jobs), each decoded and scanned like a loose file (Diablo II: Resurrected's shaders are SHAD containers, shad_shaders). Labels: /<folder>/<file ID>"""
    import casc
    with ss.open(path, 'rb') as f:
        for e in ents:
            label = f'/{rel}/{e[0]}'
            try: d = casc.read(f, e)
            except (casc.Error, zlib.error) as x: print(f'[RED] {label}: {x}; not scanned', flush=True); continue
            ss.scan_blob(d, label, out)

SHAD = b'SHADSHAD'
SHAD_CHUNK = struct.Struct('<4s4sIIIII')   # tag, second tag, count, -1 or 0, header length, data start, length (the whole chunk's, header included)
def shad_shaders(ss, d, label):
    """Diablo II: Resurrected's shader containers (data/hd/shaders/*.bin in its CASC, one stage each: 'vs_', 'ps_', 'cs_', 'hs_', 'ds_'). A tree of chunks (SHAD_CHUNK): SHAD holds TXT[ (the
    permutation option names), SYM[ (their symbols) and SHMD (tag SHMD, second word 0x2f); SHMD holds PRM[, a table of count u32 offsets from its data start, each to one BTCD chunk; a BTCD's
    data (from its header length, 0x24) is the record raw_shaders also finds in main: {u32 5, control length, code length + 0xc, code length, u32 4}, the code area, the control section.
    1.0.34: 162 files, 10,847 BTCD, 6,923 distinct shaders; every record's lengths add up to its chunk and control +0x704 is its code length. A chunk that does not fit its parent stops the file"""
    out = []
    def walk(at, end, depth):
        while at < end:
            if at + SHAD_CHUNK.size > end: ss.red(f'{label}: chunk header at {at:#x} runs past {end:#x}')
            tag, _, cnt, _, hl, ds, size = SHAD_CHUNK.unpack_from(d, at)
            if not SHAD_CHUNK.size <= hl <= ds <= size or at + size > end: ss.red(f'{label}: chunk {tag!r} at {at:#x} (header {hl:#x}, data {ds:#x}, length {size:#x}) does not fit {end:#x}')
            if tag == b'BTCD':
                sh = shad_record(d, at + hl, at + size)
                if sh is None: ss.red(f'{label}: BTCD at {at:#x} does not hold a record of its length')
                (ctl, code), where = sh, f'{label}#SHAD@{at:#x}'
                st = ss.glslc_stage(ctl, code)
                why = ss.check(where, st, ctl, code) if st else 'no stage in the code area header'
                if why: ss.red(f'{where}: {why}')
                out.append((where, st, ctl, code))
            elif tag == b'PRM[':
                if hl + 4 * cnt > ds: ss.red(f'{label}: PRM[ at {at:#x}: {cnt} offsets do not fit before its data at {ds:#x}')
                for o in struct.unpack_from(f'<{cnt}I', d, at + hl): walk(at + ds + o, at + size, depth + 1)
            elif tag in (b'SHAD', b'SHMD'): walk(at + ds, at + size, depth + 1)
            at += size
            if tag == b'BTCD' and depth: return   # a PRM[ offset names one chunk
    walk(0, len(d), 0)
    return out

def shad_record(d, at, end):
    """Diablo II: Resurrected's shader record at d[at:end]: {u32 5, control length, code length + 0xc, code length, u32 4}, the code area, the control section → (control, code), or None
    when its words or lengths are not that (a BTCD's data, and the 10 records in main)"""
    if at < 0 or at + 0x14 > end or end > len(d): return None
    w = struct.unpack_from('<5I', d, at)
    if w[0] != 5 or w[4] != 4 or w[2] != w[3] + 0xc or at + 0x14 + w[3] + w[1] != end: return None
    return d[at + 0x14 + w[3]:end], d[at + 0x14:at + 0x14 + w[3]]


def scan(ss, path, rel, head, args, found, trees):
    casc_shaders(ss, path, rel, args[2][1], found)
    return rel, ss.uniq_keys(found), ss.var_pairs(found), trees
