"""Writes the fixture program, its translation and its expected results as one file for the device runtime test
(dm/host/a32/test/a32_rt_test.c). Synthetic code only.

Layout (little-endian u32 unless noted): 'A32F', count of expected results, image size, .a32code size, .a32table size,
R_ARM_RELATIVE count, offsets of main / call_via / call_svc, MAGIC_LR, then the expected results, the image, the
.a32code file, the .a32table file, the R_ARM_RELATIVE offsets."""
import os, struct, sys, tempfile
sys.path[:0] = [os.path.dirname(__file__), os.path.join(os.path.dirname(__file__), '..')]
from test_a32_discover import build_prog   # noqa: E402
from a32.module import translate_module, write   # noqa: E402
from a32_prog import MAGIC_LR, reference   # noqa: E402


def blob():
    img, mod, text, L = build_prog()
    tr = translate_module(img, [text], mod)
    with tempfile.TemporaryDirectory() as d:
        write(tr, os.path.join(d, 'c'), os.path.join(d, 't'))
        code, table = open(os.path.join(d, 'c'), 'rb').read(), open(os.path.join(d, 't'), 'rb').read()
    relative = [r.offset for r in mod.relocs if r.type == 23]
    expect = [reference(n) for n in range(9)]
    head = b'A32F' + struct.pack('<9I', len(expect), len(img), len(code), len(table), len(relative),
                                 L['main'], L['call_via'], L['call_svc'], MAGIC_LR)
    return head + struct.pack(f'<{len(expect)}I', *expect) + img + code + table + struct.pack(f'<{len(relative)}I', *relative)


if __name__ == '__main__':
    with open(sys.argv[1], 'wb') as f: f.write(blob())
