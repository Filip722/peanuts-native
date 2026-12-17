"""Prepare the pinned nxnative instruction encoder in a private build directory."""
from hashlib import sha1
from pathlib import Path
import sys

# seedds/nxnative 3886f9fb13ee4eefca904d7d52aa7b17dc6380bf, MIT.
# Also accepts the unmodified source subset with LICENSE-nxnative.
def prepare(source, out):
    def read(path, blob):
        data = (source / path).read_bytes()
        if sha1(b'blob %d\0' % len(data) + data).hexdigest() != blob:
            raise ValueError(f'Unexpected nxnative revision in {path}')
        return data.decode('utf-8')

    license_path = 'LICENSE-nxnative' if (source / 'LICENSE-nxnative').is_file() else 'LICENSE'
    license_text = read(license_path, 'ed93689ad6ab59c679f8f92bc05ccf50f4352adc')
    header = read('dm/host/arm32.h', 'a56054f3aabe83612667f299169729941a3c26fc')
    entry = read('dm/host/arm32_entry.S', 'fca40be58f3e915fa96629b0a1c4187d025885f0')
    src = read('dm/tools/arm32_xlate.c', '0a87afd421f3333ca7a4215f399b22b21e99e2de')
    # Keep the encoder and decoder together. PN owns all storage, fixups and I/O.
    regs = src[src.index('#define REG_SP'):src.index('// ---- Dynamic code buffer')]
    enc = src[src.index('// ---- AArch64 encoders'):src.index('// ---- Minimal LZ4')]
    # A backward ARM branch has a negative displacement. Shifting it is undefined in C.
    enc = enc.replace('((int64_t)imm24 << 2)', '((int64_t)imm24 * 4)')
    out.mkdir(parents=True, exist_ok=True)
    (out / 'LICENSE-nxnative').write_text(license_text)
    (out / 'arm32.h').write_text(header)
    (out / 'arm32_entry.S').write_text(entry)
    (out / 'a32_encoder.inc').write_text('/*\n' + license_text + '*/\n' + regs + enc)


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit('usage: prepare_encoder.py <nxnative source root> <build directory>')
    prepare(Path(sys.argv[1]), Path(sys.argv[2]))
