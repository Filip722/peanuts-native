"""Pack two original, executable NSOs using the real Android code path."""
from pathlib import Path
import struct
import subprocess
import sys

root = Path(__file__).resolve().parents[4]
sys.path[:0] = [str(root / 'dm/tools/tests'), str(root / 'scripts')]
from test_pack_arm32 import module
import pack_arm32
import pack_android


def assemble(tools, name):
    src = Path(__file__).with_name(name + '.S')
    subprocess.run([tools / 'armv7a-linux-androideabi31-clang', '-c', src, '-o', name + '.o'], check=True)
    subprocess.run([tools / 'llvm-objcopy', '-O', 'binary', '-j', '.text', name + '.o', name + '.bin'], check=True)
    code = Path(name + '.bin').read_bytes()
    if not code or len(code) > 256 or len(code) % 4:
        raise ValueError('invalid ARM32 fixture: ' + name)
    return code


def executable(provider):
    # Expand the pack test's MOD0 example. Entry points cross a 64 KiB
    # dispatch boundary. Each writable segment starts on a 16 KiB boundary.
    f = module(provider)
    text = f[258:298] + bytearray(0x10040 - 40)
    ro, data = f[298:394], f[394:]
    r, d = 0x14000, 0x18000
    struct.pack_into('<III', text, 12, d, d + 88, d + 632)
    struct.pack_into('<I', ro, 36, d if provider else 0)
    struct.pack_into('<IIII', ro, 56, d, 0x102, d + 124, 23)
    struct.pack_into('<18I', data, 8, 4, r, 5, r+48, 6, r+16, 10, 6, 11, 16, 17, r+56, 18, 16, 19, 8, 0, 0)
    # push {r4,lr}, svc #0x42, blx r2 (HLE), pop {r4,pc}
    if provider:
        struct.pack_into('<4I', text, 0x10000, 0xe92d4010, 0xef000042, 0xe12fff32, 0xe8bd8010)
        struct.pack_into('<2I', text, 0x10020, 0xe2800001, 0xe12fff1e)  # add r0,r0,#1; bx lr
    else:
        struct.pack_into('<I', text, 0, 0xea0001fe)  # b main+0x800
        text[0x800:0x800+len(launch)] = launch
        # push {r4,lr}, blx r1 (sdk), add r0,r0,#1, str r0,[r3,#4], pop {r4,pc}
        struct.pack_into('<5I', text, 0x40, 0xe92d4010, 0xe12fff31, 0xe2800001, 0xe5830004, 0xe8bd8010)
        struct.pack_into('<I', text, 0x60, 0xe7f000f0)  # UDF
        # mrc p15,0,r1,c13,c0,3 (TPIDRURO), str r0,[r1], ldr r0,[r1], bx lr
        struct.pack_into('<4I', text, 0x70, 0xee1d1f70, 0xe5810000, 0xe5910000, 0xe12fff1e)
        # svc GetSystemTick, save r0:r1 and a preserved r3 through r2, bx lr
        struct.pack_into('<5I', text, 0x80, 0xef00001e, 0xe5820000, 0xe5821004, 0xe5823008, 0xe12fff1e)
        # A different 24-bit SVC with the same low byte must stay unsupported.
        struct.pack_into('<2I', text, 0xa0, 0xef00011e, 0xe12fff1e)
        text[0x100:0x100+len(counters)] = counters
        # Unsupported MRRC p15,2,r0,r1,c14 must still trap.
        struct.pack_into('<2I', text, 0x200, 0xec510f2e, 0xe12fff1e)
        text[0x300:0x300+len(threads)] = threads
        text[0x400:0x400+len(lifecycle)] = lifecycle
        text[0x500:0x500+len(sync)] = sync
        text[0x600:0x600+len(memory)] = memory
        text[0x700:0x700+len(integration)] = integration
    header = f[:256]
    struct.pack_into('<I', header, 12, 0)
    struct.pack_into('<12I', header, 16, 256, 0, len(text), 0, 256+len(text), r, 96, 0,
                     352+len(text), d, 96, 544)
    struct.pack_into('<I', header, 96, len(text))
    return header + text + ro + data


test_invalid = sys.argv[2:] == ['--invalid-threads']
tools = Path(sys.argv[1])
counters = assemble(tools, 'counter')
threads = assemble(tools, 'thread')
lifecycle = assemble(tools, 'lifecycle')
sync = assemble(tools, 'sync')
memory = assemble(tools, 'memory')
integration = assemble(tools, 'integration')
launch = assemble(tools, 'launch')
dump = Path.cwd() / 'dump'
exe = dump / 'base/exefs'
exe.mkdir(parents=True)
(dump / 'base/romfs').mkdir()
meta = bytearray(161)  # force unaligned serialized indexes
meta[:4] = b'META'
meta[12] = 4
meta[14:16] = bytes([37, 2])  # main thread priority and default core
struct.pack_into('<II', meta, 112, 128, 32)
meta[128:132] = b'ACI0'
struct.pack_into('<Q', meta, 144, 0x0100000000010000)
(exe / 'main.npdm').write_bytes(meta)
for i, name in enumerate(('main', 'sdk')):
    (exe / name).write_bytes(executable(i))


def pack(folder, pin):
    sys.argv = ['pack_android.py', str(dump), '--experimental-arm32', '--code-only', '--in-process', '--out', folder]
    received = []
    pack_android.main(arm32_pin_sink=received.append)
    record, = received
    title, version, revision, digest = pack_arm32.PIN.unpack(record)
    if (title, version) != (0x0100000000010000, 0):
        raise ValueError('wrong synthetic identity')
    if pin == 'trusted':
        Path('fixture.pin').write_bytes(record)
    return ('static const NxArm32Pin ' + pin + ' = {0x0100000000010000ull, 0, {' +
            ','.join(map(str, revision)) + '}, {' + ','.join(map(str, digest)) + '}};\n')


pins = pack('code', 'trusted')
# Keep the original inputs for the on-device Prepare test before making
# the compact negative fixture below.
Path('inputs').mkdir()
for name in ('main.npdm', 'main', 'sdk'):
    (Path('inputs') / name).write_bytes((exe / name).read_bytes())
# The small fixture places rodata and data on distinct 4 KiB pages within
# one 16 KiB page. It may always be inspected. Never run its data as code.
for i, name in enumerate(('main', 'sdk')):
    (exe / name).write_bytes(module(i))
pins += pack('compact', 'compact')
# Generate correctly pinned negative inputs only for the standalone test.
if test_invalid:
    for name, priority, core in [('bad_priority', 64, 0), ('bad_core', 44, 4)]:
        meta[14:16] = bytes([priority, core])
        (exe / 'main.npdm').write_bytes(meta)
        pins += pack(name, name)
Path('fixture.h').write_text(pins)
