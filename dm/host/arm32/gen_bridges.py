"""Generate a reviewed A32 force list from PN's native declarations."""
from pathlib import Path
import re
import sys

# Adapted from seedds/nxnative gen_arm32_bridges.py (MIT, LICENSE-nxnative).
# Struct returns, pointers, big-stack entries and callbacks need separate adapters.
FORCE = re.compile(
    r'^\s*HLE_FORCE\s*\(\s*"([A-Za-z0-9_]+)"\s*,\s*"(?:[^"\\]|\\.)*"\s*,\s*'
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
    return ''.join(f'{{"{name}", {abi}}},\n' for name, (_, abi) in sorted(rows.items()))


if __name__ == '__main__':
    Path(sys.argv[1]).write_text(generate(Path(__file__).resolve().parents[1]))
