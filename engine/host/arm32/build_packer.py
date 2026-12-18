"""Build only the ARM32 packer's data-only shared library. No guest execution."""
import argparse
import hashlib
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import tempfile

from prepare_encoder import prepare

HERE = Path(__file__).resolve().parent
IMPORT = HERE.parents[1] / 'peanuts/import'


def build(source, output, ndk=None):
    output = output.resolve()
    if output.is_relative_to(HERE.parents[2]):
        raise ValueError('put the native packer build outside the repository')
    output.mkdir(parents=True, exist_ok=True)
    cc = os.environ.get('CC', 'cc')
    flags = ['-shared', '-fPIC']
    ext = '.so'
    if ndk:
        host = {'Darwin': 'darwin-x86_64', 'Linux': 'linux-x86_64'}[platform.system()]
        cc = ndk / 'toolchains/llvm/prebuilt' / host / 'bin/aarch64-linux-android33-clang'
        flags += ['-Wl,-z,defs,-z,max-page-size=16384', '-Wl,-soname,libpna32pack.so']
    elif sys.platform == 'darwin':
        flags, ext = ['-dynamiclib'], '.dylib'
    lib = output / ('libpna32pack' + ext)
    with tempfile.TemporaryDirectory(dir=output) as directory:
        tmp = Path(directory)
        prepare(source, tmp)
        sources = [HERE / f for f in ('loader.c', 'nso.c', 'translate.c')] + [IMPORT / 'nx_lz4.c', IMPORT / 'nx_crypto.c']
        headers = [HERE / f for f in ('loader.h', 'loader_internal.h', 'translate.h')] + [
            IMPORT / 'nx_internal.h', IMPORT / 'nx_compat.h', IMPORT / 'nx_crypto.h',
            tmp / 'arm32.h', tmp / 'arm32_entry.S', tmp / 'a32_encoder.inc']
        # Same identity for host and phone. Never key cached translations on build paths.
        digest = hashlib.sha256()
        for f in sources + headers + [Path(__file__)]:
            digest.update(f.name.encode() + b'\0' + hashlib.sha256(f.read_bytes()).digest())
        stamp = tmp / 'stamp.c'
        stamp.write_text('const char *pn_a32_pack_v1(void) { return "' + digest.hexdigest() + '"; }\n')
        exports = ['pn_a32_pack_v1', 'a32_load_nso', 'a32_translate', 'a32_code', 'a32_index_valid',
                   'a32_translation_free', 'a32_free']
        if ext == '.so':
            version = tmp / 'exports.map'
            version.write_text('{ global: ' + '; '.join(exports) + '; local: *; };\n')
            flags.append('-Wl,--version-script=' + str(version))
        else:
            flags.extend('-Wl,-exported_symbol,_' + n for n in exports)
        subprocess.run([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *flags, '-I', tmp,
                        *sources, stamp, '-o', tmp / lib.name], check=True)
        shutil.copyfile(tmp / 'LICENSE-nxnative', output / 'LICENSE-nxnative')
        os.replace(tmp / lib.name, lib)
    return lib


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path, help='pinned nxnative root')
    parser.add_argument('output', type=Path, help='external library directory')
    parser.add_argument('--ndk', type=Path, help='cross-build for Android arm64-v8a')
    args = parser.parse_args()
    print(build(args.source, args.output, args.ndk))
