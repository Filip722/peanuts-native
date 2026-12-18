"""Pack two original, executable NSOs using the real Android code path."""
from pathlib import Path
import struct
import subprocess
import sys

root = Path(__file__).resolve().parents[4]
sys.path[:0] = [str(root / 'packer/tests'), str(root / 'scripts')]
from test_pack_arm32 import module
import pack_arm32
import pack_android


def assemble(tools, name, limit=256, link=False):
    src = Path(__file__).with_name(name + '.S')
    subprocess.run([tools / 'armv7a-linux-androideabi31-clang', '-c', src, '-o', name + '.o'], check=True)
    if link:  # BL to a label is left as a relocation: link at 0 so the copied bytes hold the real offsets
        subprocess.run([tools / 'ld.lld', '-Ttext=0', '-e', '0', name + '.o', '-o', name + '.o'], check=True)
    subprocess.run([tools / 'llvm-objcopy', '-O', 'binary', '-j', '.text', name + '.o', name + '.bin'], check=True)
    code = Path(name + '.bin').read_bytes()
    if not code or len(code) > limit or len(code) % 4:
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
        text[0x900:0x900+len(condition)] = condition
        text[0xa00:0xa00+len(getinfo)] = getinfo
        text[0xb00:0xb00+len(port)] = port
        text[0xc00:0xc00+len(scheduling)] = scheduling
        text[0xd00:0xd00+len(kernel)] = kernel
        text[0xe00:0xe00+len(display)] = display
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
        text[0x1000:0x1000+len(calls)] = calls
    header = f[:256]
    struct.pack_into('<I', header, 12, 0)
    struct.pack_into('<12I', header, 16, 256, 0, len(text), 0, 256+len(text), r, 96, 0,
                     352+len(text), d, 96, 544)
    struct.pack_into('<I', header, 96, len(text))
    return header + text + ro + data


def startup_module(name, variant, stubs):
    # Construct small, independent NSOs. Offset zero must never be executed.
    main = name == 'main'
    entries = {'nninitStartup': 6, 'nnMain': 10} if main else {
        '_init_libc0': 0, 'nnosInitialize': 1, '_init_libc1': 2,
        'nninitInitializeSdkModule': 3, '_ZN2nn2os11SetHostArgcEi': 4,
        '_ZN2nn2os11SetHostArgvEPPc': 5, '_init_libc2': 7}
    if variant == 'misplaced':
        if main:
            del entries['nninitStartup']
        else:
            entries['nninitStartup'] = 6
    if variant == 'noentry':
        entries.clear()
    r, d = 0x4000, 0x8000
    text = bytearray(64) + stubs
    struct.pack_into('<II4sIII', text, 0, 0, 8, b'MOD0', d-8, d+48, d+144)
    if variant == 'early' and not main:
        struct.pack_into('<I', text, 64+3*8, 0xef00000a)  # ExitThread
    strings, symbols = bytearray(1), bytearray(16)
    for key, index in entries.items():
        kind = 0x11 if variant == 'object' and key == 'nnMain' else 0x12
        symbols += struct.pack('<IIIBBH', len(strings), 64+8*index, 8, kind, 0, 1)
        strings += key.encode() + b'\0'
    count = len(entries) + 1
    chains = [0] + list(range(2, count)) + ([0] if entries else [])
    table = struct.pack('<' + 'I'*(3+count), 1, count, int(bool(entries)), *chains)
    sym, string = len(table), len(table)+len(symbols)
    ro = table + symbols + strings
    init = 64 + 8*(8 if main else 9)
    if variant == 'badinit' and not main:
        init = 8  # MOD0, inside text but not executable
    data = struct.pack('<14I', 4,r, 5,r+string, 6,r+sym, 10,len(strings), 11,16, 12,init, 0,0)
    header = bytearray(256)
    header[:4] = b'NSO0'
    struct.pack_into('<12I', header, 16, 256,0,len(text),0, 256+len(text),r,len(ro),0,
                     256+len(text)+len(ro),d,len(data),96)
    struct.pack_into('<3I', header, 96, len(text), len(ro), len(data))
    struct.pack_into('<4I', header, 144, string, len(strings), sym, len(symbols))
    return header + text + ro + data


test_invalid = sys.argv[2:] == ['--invalid-threads']
tools = Path(sys.argv[1])
counters = assemble(tools, 'counter')
threads = assemble(tools, 'thread')
lifecycle = assemble(tools, 'lifecycle')
sync = assemble(tools, 'sync')
memory = assemble(tools, 'memory')
integration = assemble(tools, 'integration')
calls = assemble(tools, 'calls', 1024, link=True)  # placed alone at main+0x1000
launch = assemble(tools, 'launch')
condition = assemble(tools, 'condition')
getinfo = assemble(tools, 'getinfo')
port = assemble(tools, 'port')
scheduling = assemble(tools, 'scheduling')
kernel = assemble(tools, 'kernel')
display = assemble(tools, 'display') if sys.argv[2:] == ['--display'] else b''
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
if display:
    Path('fixture.h').write_text(pins)
    sys.exit(0)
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
    meta[14:16] = bytes([37, 2])
    (exe / 'main.npdm').write_bytes(meta)
    stubs = assemble(tools, 'startup')
    for variant in ('boot', 'misplaced', 'badinit', 'object', 'noentry', 'early'):
        for name in ('main', 'sdk'):
            (exe / name).write_bytes(startup_module(name, variant, stubs))
        pins += pack(variant, variant)
Path('fixture.h').write_text(pins)
