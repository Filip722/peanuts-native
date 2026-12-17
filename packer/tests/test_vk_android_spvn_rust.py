"""The Rust post-passes (crates/spv-passes, the spvn_* ABI that libpeanuts_pack.so exports) against the Python ones (vk_android_spv.py) over a real shader set:
every module goes through finish()'s steps (test_vk_android_spvn.steps) with both, and every step's result and the module's bytes after it must be equal; a module
the library leaves to the Python (Fallback) is made by the Python in finish() anyway. The fixtures' comparison is test_vk_android_spvn.py's; here RUST_SOURCE and
the tool. Any change in these bytes moves DMSH_VK_CHAIN.

As a tool: test_vk_android_spvn_rust.py [--rust <lib>] [--json <out>] <dir or .spv> ... compares every SPIR-V module under the paths (loose files or the modules
of a dmsh_vk.lib; each content once; the stage from a name <key>.<stage>.spv, else from the entry point) with the library vk_android_spvn.py loads (or <lib>) and
prints the identical and different counts and, per difference, the step and the first differing byte."""
import argparse
import ctypes
import hashlib
import importlib.util
import json
import os
import struct
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / 'packer'))
sys.path.insert(0, str(HERE))
import vk_android_spv as spv  # noqa: E402
import vk_android_spvn as spvn  # noqa: E402
from test_vk_android_spvn import FIXTURES, steps  # noqa: E402

STAGES = {0: 'vs', 1: 'hs', 2: 'ds', 3: 'gs', 4: 'ps', 5: 'cs'}   # OpEntryPoint execution model → finish()'s stage


def load_rust(path):
    """vk_android_spvn.py once more, bound to the Rust library (its tag must be RUST_SOURCE: one built from other sources is refused) → the module, or None"""
    lib = ctypes.CDLL(str(path))
    lib.spvn_abi.restype, lib.spvn_source.restype = ctypes.c_int, ctypes.c_char_p
    if lib.spvn_abi() != 1: return None
    tag = lib.spvn_source().decode()
    if tag != spvn.RUST_SOURCE: return None   # other Rust sources than this tree's
    spec = importlib.util.spec_from_file_location('vk_android_spvn_rust', ROOT / 'packer' / 'vk_android_spvn.py')
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    old = os.environ.get('DMSH_VK_SPVN')
    try:
        os.environ['DMSH_VK_SPVN'] = '0'; spec.loader.exec_module(mod)
        os.environ['DMSH_VK_SPVN'] = str(path); mod._load()
    finally:
        if old is None: os.environ.pop('DMSH_VK_SPVN', None)
        else: os.environ['DMSH_VK_SPVN'] = old
    mod.__dict__['available'] = mod.LIB is not None
    return mod if mod.LIB is not None else None


def stage_of(data, name=''):
    """<key>.<stage>.spv's stage, else the first OpEntryPoint's execution model; None for no SPIR-V"""
    parts = name.split('.')
    if len(parts) >= 3 and parts[-1] == 'spv' and parts[-2] in STAGES.values(): return parts[-2]
    if len(data) < 20 or len(data) % 4 or struct.unpack_from('<I', data)[0] != spv.MAGIC: return None
    w = struct.unpack('<%dI' % (len(data) // 4), data); i = 5
    while i < len(w):
        n, op = w[i] >> 16, w[i] & 0xFFFF
        if n == 0: return None
        if op == 15: return STAGES.get(w[i + 1])
        i += n
    return None


def run(S, data, stage):
    """→ ('ok', steps) or ('raise', exception name) — Fallback is what finish() answers by making the shader with the Python"""
    try: return 'ok', steps(S, data, stage)
    except Exception as e: return 'raise', type(e).__name__, str(e)   # noqa: BLE001 (a raise in either library is a result to compare)


def first_diff(a, b):
    n = min(len(a), len(b))
    return next((i for i in range(n) if a[i] != b[i]), n)


def compare(C, R, data, stage, outcomes=None):
    """None when C (the Python passes) and R (the library) give the same results and bytes at every step, or R falls back (finish() then runs C); else what
    differs first; outcomes counts R's ('ok' or the raise)"""
    (kc, c, *wc), (kr, r, *wr) = run(C, data, stage), run(R, data, stage)
    if outcomes is not None: outcomes[r if kr == 'raise' else 'ok'] = outcomes.get(r if kr == 'raise' else 'ok', 0) + 1
    if (kc, c) == (kr, r) or (kr, r) == ('raise', 'Fallback'): return None
    if kc != kr or kc == 'raise':   # where it raised: the library's function and line (spvn_why), or the Python's message
        return {'step': 'outcome', 'python': f'{c}: {wc[0]}' if kc == 'raise' else 'ok', 'rust': f'{r}: {wr[0]}' if kr == 'raise' else 'ok'}
    if [s for s, _, _ in c] != [s for s, _, _ in r]: return {'step': 'steps', 'python': [s for s, _, _ in c], 'rust': [s for s, _, _ in r]}
    for (s, a, ab), (_, b, bb) in zip(c, r):
        if a != b: return {'step': s, 'what': 'result', 'python': repr(a)[:200], 'rust': repr(b)[:200]}
        if ab != bb: return {'step': s, 'what': 'bytes', 'offset': first_diff(ab, bb), 'python_len': len(ab), 'rust_len': len(bb)}
    return {'step': '?'}


def blobs(f):
    """(name, bytes) of a file: a dmsh_vk.lib gives every module it stores (the finished modules, run through the steps again), any other file itself"""
    if f.name != 'dmsh_vk.lib':
        yield str(f), f.read_bytes() if f.stat().st_size <= 64 << 20 else b''
        return
    import vk_android_delta as delta
    try: from compression import zstd   # as vk_android_build.py: Python 3.14, else backports.zstd; without one only raw modules read
    except ImportError:
        try: from backports import zstd   # pyright: ignore[reportMissingImports]
        except ImportError: zstd = None
    L = delta.Library(str(f))
    for i in range(L.ne):
        key, _, _, _, mods = L.entry(i)
        for variant, _, stored, codec in mods: yield f'{f}:{key}:{variant}', delta.spirv(stored, codec, zstd)


def modules(paths, skipped=None):
    """(name, data, stage) for every SPIR-V module under paths (loose files, or the modules of a dmsh_vk.lib), each content once; skipped counts the rest by why"""
    seen, skipped = set(), {} if skipped is None else skipped
    for p in map(Path, paths):
        for name, data in ((n, d) for f in sorted(p.rglob('*') if p.is_dir() else [p]) if f.is_file() for n, d in blobs(f)):
            stage = stage_of(data, Path(name).name)
            if stage is None or stage == 'hs':   # no SPIR-V, no stage finish()'s steps know (tessellation control has none)
                skipped[stage or 'not a module'] = skipped.get(stage or 'not a module', 0) + 1; continue
            h = hashlib.sha256(data).digest()
            if h in seen: skipped['duplicate'] = skipped.get('duplicate', 0) + 1; continue
            seen.add(h); yield name, data, stage


class RustSource(unittest.TestCase):
    def test_rust_source_current(self):
        """vk_android_spvn.py's RUST_SOURCE is the hash of crates/spv-passes/src (what the Rust library embeds), so a change of the Rust passes moves the tools
        digest (vk_android_build.py VK_FILES has vk_android_spvn.py) and an older Rust library is refused"""
        self.assertEqual(spvn.RUST_SOURCE, spvn.rust_source_sha(), 'crates/spv-passes/src changed: set RUST_SOURCE in packer/vk_android_spvn.py to this value')


class Tool(unittest.TestCase):
    def test_library_input(self):
        """A dmsh_vk.lib gives its modules (the form a phone's shader set comes in)"""
        import tempfile
        from test_android_shader_delta import write_lib
        files = sorted(FIXTURES.glob('*.spv'))
        with tempfile.TemporaryDirectory() as d:
            write_lib(Path(d) / 'dmsh_vk.lib', '111111111111', shaders=[(f'{i:016x}', [f.read_bytes()], b'') for i, f in enumerate(files)], codec=0)
            got = list(modules([d]))
        self.assertEqual(sorted(m for _, m, _ in got), sorted(f.read_bytes() for f in files))
        self.assertEqual(sorted(s for _, _, s in got), sorted(f.name.split('.')[1] for f in files))

    @unittest.skipUnless(spvn.available, f'no post-pass library: {spvn.WHY}')
    def test_harness_sees_a_difference(self):
        """compare() reports a changed byte (so a pass of a comparison is not one of two equal empty logs)"""
        data = (FIXTURES / '1eb74749b0d762c8.ps.spv').read_bytes()
        self.assertGreater(len(steps(spvn, data, 'ps')), 10)
        class Flipped:   # the library with the header generator byte of every module it hands out changed
            def __getattr__(self, n): return getattr(spvn, n)
            class Module(spvn.Module):
                def data(self): d = bytearray(super().data()); d[8] ^= 1; return bytes(d)   # the generator word: passes ignore it
        self.assertIsNone(compare(spv, spvn, data, 'ps'))
        self.assertEqual((compare(spv, Flipped(), data, 'ps') or {}).get('what'), 'bytes')
        self.assertEqual(first_diff(b'abcd', b'abXd'), 2)
        self.assertEqual(first_diff(b'ab', b'abc'), 2)


def main(argv=None):
    ap = argparse.ArgumentParser(description='Python vs Rust SPIR-V post-passes over a shader set')
    ap.add_argument('--rust', help='the library to compare (default: the one vk_android_spvn.py loads)')
    ap.add_argument('--json')
    ap.add_argument('paths', nargs='+')
    a = ap.parse_args(argv)
    R = load_rust(a.rust) if a.rust else spvn if spvn.available else sys.exit(f'no post-pass library: {spvn.WHY}')
    if R is None: sys.exit(f'{a.rust}: not a spvn ABI 1 library built from this tree (RUST_SOURCE)')
    same, diff, by_stage, outcomes, skipped = 0, [], {}, {}, {}
    for i, (name, data, stage) in enumerate(modules(a.paths, skipped)):
        d = compare(spv, R, data, stage, outcomes)
        by_stage[stage] = by_stage.get(stage, 0) + 1
        if d is None: same += 1
        else: d['module'] = name; d['stage'] = stage; diff.append(d)
        if (i + 1) % 1000 == 0: print(f'{i + 1} modules, {len(diff)} different', flush=True)
    out = {'modules': same + len(diff), 'identical': same, 'different': len(diff), 'stages': by_stage, 'rust_outcomes': outcomes, 'skipped': skipped, 'differences': diff}
    print(json.dumps({k: v for k, v in out.items() if k != 'differences'}))
    for d in diff[:50]: print(json.dumps(d))
    if a.json: Path(a.json).write_text(json.dumps(out, indent=1), encoding='utf-8', newline='')
    if not same + len(diff): sys.exit('no SPIR-V module under the paths')
    return 1 if diff else 0


if __name__ == '__main__':
    if any(a == '--rust' or os.path.exists(a) for a in sys.argv[1:]): sys.exit(main())   # paths: the tool; else unittest's arguments
    unittest.main()
