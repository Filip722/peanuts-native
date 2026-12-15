"""Generate a reviewed A32 force list from PN's native declarations."""
from pathlib import Path
import re
import sys

# Adapted from seedds/nxnative gen_arm32_bridges.py (MIT, LICENSE-nxnative).
# Struct returns, pointers, big-stack entries and callbacks need separate adapters.
FORCE = re.compile(
    r'^\s*HLE_FORCE\s*\(\s*"([A-Za-z0-9_]+)"\s*,\s*(?:WHY\s*)?"(?:[^"\\]|\\.)*"\s*,\s*'
    r'([^,]+?)\s*,\s*(\w+)\s*,\s*([^)]*)\)', re.M)
ALLOWED = {
    'hle_sdkinit.c': {
        'h_nndiagStartup': 'void', 'h_oe_Initialize': 'void', 'h_aoc_Initialize': 'void',
        'h_err_InitCtx': 'void', 'h_fs_InitApp': 'void', 'h_pctl_Initialize': 'void',
        'h_diag_AbortObs': 'void',
    },
    'hle_oe.c': {'h_oe_StoreDemo': 'unsigned'},
    'hle_fs.c': {'h_fs_SetPrio': 'void', 'h_fs_AccessLog': 'unsigned',
                 'h_fs_AccessLogMask': 'unsigned'},
}
PARAMS = {'h_fs_SetPrio': 'int prio', 'h_fs_AccessLogMask': 'unsigned mask'}
ABI = {('void', 'void'): 'A32_VOID', ('unsigned', 'void'): 'A32_U32',
       ('void', 'int prio'): 'A32_VOID_I32', ('unsigned', 'unsigned mask'): 'A32_U32_U32'}


# Only the size_t argument changes its mangling between the two ABIs.
GRAPHICS = (
    ('hle_nv.c', '_ZN2nv18InitializeGraphicsEPvm', '_ZN2nv18InitializeGraphicsEPvj',
     'void', 'h_nv_Init', 'void *mem, unsigned long size', 'A32_NV_INIT'),
    ('nvn/hle_nvn.c', 'nvnBootstrapLoader', 'nvnBootstrapLoader',
     'void *', 'h_nvnBootstrapLoader', 'const char *name', 'A32_NV_BOOT'),
)


DISPLAY = (
    ('gfx/hle_vi.c', '_ZN2nn2vi10InitializeEv', 'void', 'h_vi_Init', 'void', 'A32_VOID'),
    ('gfx/hle_vi.c', '_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE',
     'Result', 'h_vi_OpenDisp', 'void **out', 'A32_VI_DISPLAY'),
    ('gfx/hle_vi.c', '_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE',
     'Result', 'h_vi_CreateLayer', 'void **out, void *disp', 'A32_VI_LAYER'),
    ('gfx/hle_vi.c', '_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE',
     'Result', 'h_vi_GetNative', 'void **out, void *layer', 'A32_VI_WINDOW'),
    ('host/hle_sdk16.c', '_ZN2nn2vi20GetDisplayVsyncEventEPNS_2os15SystemEventTypeEPNS0_7DisplayE',
     'Result', 'h_vi_VsyncEvent', 'void *ev, void *disp', 'A32_VI_VSYNC'),
)


def generate(host):
    rows = {}
    for file, wanted in ALLOWED.items():
        for name, result, fn, params in FORCE.findall((host / file).read_text()):
            if fn not in wanted:
                continue
            if result != wanted[fn] or params.strip() != PARAMS.get(fn, 'void') or name in rows:
                raise ValueError(f'unsupported or duplicate ARM32 binding: {fn}')
            rows[name] = (fn, ABI[result, params.strip()])
    if sorted(fn for fn, _ in rows.values()) != sorted(fn for group in ALLOWED.values() for fn in group):
        raise ValueError('ARM32 host bindings changed, review the signatures')
    result = []
    for file, native, guest, ret, fn, args, abi in GRAPHICS:
        matches = [row for row in FORCE.findall((host.parent / 'gfx' / file).read_text())
                   if row[0] == native]
        if matches != [(native, ret, fn, args)] or guest in rows:
            raise ValueError(f'graphics host signature changed: {native}')
        result.append(f'{{"{guest}", "{native}", {abi}}},')
    result.extend(f'{{"{name}", "{name}", {abi}}},' for name, (_, abi) in sorted(rows.items()))
    for file, name, ret, fn, args, abi in DISPLAY:
        matches = [row for row in FORCE.findall((host.parent / file).read_text()) if row[0] == name]
        if matches != [(name, ret, fn, args)] or name in rows:
            raise ValueError(f'display host signature changed: {name}')
        result.append(f'{{"{name}", "{name}", {abi}}},')
    return '\n'.join(result) + '\n'


def graphics_names(host):
    names = (host.parent / 'gfx/nvn/names.txt').read_text().splitlines()
    if not names or len(set(names)) != len(names) or any(
            not re.fullmatch(r'nvn[A-Za-z0-9_]{1,92}', name) for name in names):
        raise ValueError('invalid NVN name table')
    return ''.join(f'A32_NVN({name})\n' for name in names)


if __name__ == '__main__':
    host = Path(__file__).resolve().parents[1]
    output = Path(sys.argv[1])
    output.write_text(generate(host))
    output.with_name('a32_nvn.inc').write_text(graphics_names(host))
