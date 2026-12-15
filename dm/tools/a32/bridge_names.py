"""Which symbols of a 32-bit game the host's replacements stand for. The host replaces SDK functions by their 64-bit
mangled names (HLE_FORCE in dm/host); the 32-bit SDK mangles the same declarations differently where a type's width
differs: size_t and uint64_t are both m on 64-bit but j and y on 32-bit, ptrdiff_t and int64_t both l but i and x.

match() tries every 32-bit spelling of a 64-bit name (type letters only: identifiers, which the mangling prefixes with
their length, are left alone) and takes one only when exactly one spelling is a symbol of the game.

    python3 -m a32.bridge_names <module>... > bridge_names.tsv     (32-bit name, tab, 64-bit name)
"""
import glob
import itertools
import os
import re
import sys

ALT = {'m': 'jy', 'l': 'ix'}
FORCE = re.compile(r'\bHLE_FORCE(?:_BIG)?\(\s*"([^"]+)"')


def force_names(dirs):
    names = set()
    for d in dirs:
        for path in glob.glob(os.path.join(d, '*.c')):
            with open(path, encoding='utf-8', errors='replace') as f: names.update(FORCE.findall(f.read()))
    return sorted(names)


def _type_positions(name):
    """indexes of m / l type letters in a mangled name, skipping <length><identifier> runs"""
    out, i = [], 0
    while i < len(name):
        if name[i].isdigit():
            j = i
            while j < len(name) and name[j].isdigit(): j += 1
            i = j + int(name[i:j])
            continue
        if name[i] in ALT and i > 1: out.append(i)
        i += 1
        if name[i - 2] == 'L' and name[i - 1].islower():   # L<type><number>E: a template's literal, its digits no length
            while i < len(name) and name[i] != 'E': i += 1
    return out


def spellings(name, limit=256):
    pos = _type_positions(name)
    if not pos: return [name]
    out = []
    for combo in itertools.product(*(ALT[name[p]] for p in pos)):
        s = list(name)
        for p, c in zip(pos, combo): s[p] = c
        out.append(''.join(s))
        if len(out) >= limit: break
    return out


def match(force64, defs32):
    """-> ({32-bit name: 64-bit name}, [64-bit names with more than one 32-bit candidate])"""
    got, ambiguous = {}, []
    for n in force64:
        if n in defs32: got[n] = n; continue
        hits = [s for s in spellings(n) if s in defs32]
        if len(hits) == 1: got[hits[0]] = n
        elif len(hits) > 1: ambiguous.append(n)
    return got, ambiguous


def main(argv):
    here = os.path.dirname(os.path.abspath(__file__))
    sys.path.insert(0, os.path.dirname(here))
    import nso
    from a32.nso32 import read_module32
    defs = set()
    for path in argv[1:]:
        img = bytes(nso.read(path).image)
        defs.update(s.name for s in read_module32(img).symbols if s.defined and s.name)
    host = os.path.join(here, '..', '..', 'host')
    got, ambiguous = match(force_names([host, os.path.join(host, 'android')]), defs)
    for n32 in sorted(got): print(f'{n32}\t{got[n32]}')
    print(f'# {len(got)} bound, {len(ambiguous)} ambiguous: {" ".join(ambiguous)}', file=sys.stderr)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
