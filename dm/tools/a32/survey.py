"""Survey of a 32-bit game's ExeFS: python3 -m a32.survey <exefs dir> (from dm/tools). Prints TSV: the NPDM's META facts,
then per module its segments, relocation types, symbol and exidx counts, and the instruction census (a linear sweep of
text through decode_any, so literal pools inside text show up as noise; the census of reached code is the translator's).
Prints facts about the game's code only: keep the output in the work folder, outside the repository."""
import collections
import os
import struct
import sys

from .decode import decode_any
from .nso32 import read_module32, npdm_info


def census(img, segments):
    """Counter: dynarmic handler name -> count over the text segment's words; '(undecoded)' for words nothing takes"""
    off, size = segments[0]
    seen, out = {}, collections.Counter()
    for (w,) in struct.iter_unpack('<I', img[off:off + size - size % 4]):
        name = seen.get(w)
        if name is None:
            i = decode_any(w)
            name = seen[w] = i.name if i else '(undecoded)'
        out[name] += 1
    return out


def main(argv):
    import nso
    d = argv[1]
    info = npdm_info(open(os.path.join(d, 'main.npdm'), 'rb').read())
    print(f'npdm\tis64\t{info.is64}\tas_type\t{info.as_type}\tsystem_resource_size\t{info.system_resource_size:#x}\tmain_stack\t{info.main_stack:#x}')
    total = collections.Counter()
    for name in sorted(os.listdir(d)):
        if name.endswith('.npdm') or name == 'rtld': continue
        m = nso.read(os.path.join(d, name))
        img = bytes(m.image)
        mod = read_module32(img)
        print(f'module\t{name}\t' + '\t'.join(f'{o:#x}+{s:#x}' for o, s in m.segments) + f'\tbss\t{m.bss:#x}')
        print(f'relocs\t{name}\t' + '\t'.join(f'{t}:{n}' for t, n in sorted(collections.Counter(r.type for r in mod.relocs).items())))
        print(f'symbols\t{name}\tdefined\t{sum(s.defined for s in mod.symbols)}\timports\t{sum(not s.defined for s in mod.symbols)}'
              f'\texidx\t{len(mod.exidx_functions)}\tinit_array\t{len(mod.init_array)}')
        c = census(img, m.segments)
        total += c
        for form, n in c.most_common(): print(f'census\t{name}\t{form}\t{n}')
    for form, n in total.most_common(): print(f'census\tALL\t{form}\t{n}')


if __name__ == '__main__':
    sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    main(sys.argv)
