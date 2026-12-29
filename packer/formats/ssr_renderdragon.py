# RenderDragon NVN material records (nxnative 125321d87c). See shader_readers.py for the scan contract.
import re
import struct

RENDERDRAGON_MATERIAL = struct.pack('<Q', 0x0A11DA1A)
RENDERDRAGON_GRAPHICS = re.compile(rb'[VF]SH\x05')
MAGICS = ((0, RENDERDRAGON_MATERIAL),)
JOB = None


def renderdragon_nvn_material(ss, d, label):
    """RenderDragon's size-prefixed bgfx v5 graphics entries with NVN payloads.

    The variable-length reflection data ends in two u32 sizes, then the NVN control and code
    sections. The stored control size includes padding that its internal size can omit.
    """
    rows = []
    end = len(RENDERDRAGON_MATERIAL)
    for match in RENDERDRAGON_GRAPHICS.finditer(d):
        start = match.start()
        if start - 4 < end:
            continue
        stop = start + struct.unpack_from('<I', d, start - 4)[0]
        section = d.find(ss.CTL_MAGIC, start + 18, stop)
        if section < 0:
            continue
        where = f'{label} bgfx entry at {start:#x}'
        if section + 0x708 > stop or stop > len(d):
            ss.red(f'{where}: NVN sections exceed the bgfx entry')
        nctl, ncode = struct.unpack_from('<II', d, section - 8)
        gpu = section + nctl
        if nctl < 0x708 or ncode < 0x80 or gpu + ncode != stop:
            ss.red(f'{where}: bgfx entry size does not match the NVN sections')
        stage = 'vs' if d[start] == ord('V') else 'ps'
        ctl, code = d[section:gpu], d[gpu:stop]
        why = ss.check(where, stage, ctl, code)
        if why or ss.sph_stage(code) != stage:
            ss.red(f'{where}: {why or "SPH stage does not match the bgfx tag"}')
        rows.append((where, stage, ctl, code, d[start + 4:start + 8]))
        end = stop

    # Each material variation stores its vertex and fragment entries together and shares an I/O hash.
    if len(rows) % 2:
        ss.red(f'{label}: incomplete RenderDragon shader pair')
    found = []
    for index in range(0, len(rows), 2):
        vs, ps = rows[index:index + 2]
        if vs[1] != 'vs' or ps[1] != 'ps' or vs[4] != ps[4]:
            ss.red(f'{vs[0]}: inconsistent RenderDragon shader pair')
        where = f'{label}#var{index // 2}'
        found.extend((where, *row[1:4]) for row in (vs, ps))
    return found


def scan(ss, path, rel, head, args, found, trees):
    with ss.open(path, 'rb') as f:
        found.extend(renderdragon_nvn_material(ss, f.read(), '/' + rel))
    return rel, ss.uniq_keys(found), ss.var_pairs(found), trees
