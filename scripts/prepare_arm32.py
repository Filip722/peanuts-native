"""Run inside PackEngine on a private staging slot. No launch pin in the tool log."""
import os
from pathlib import Path
import sys

import pack_android


def prepare(dump, version, code, receipt):
    # Arm32Store creates the empty slot and owns its parent directory.
    if receipt != code.parent / 'receipt' or code.name not in ('code0', 'code1'):
        raise ValueError('invalid ARM32 staging layout')
    pins = []
    saved = sys.argv
    try:
        sys.argv = ['pack_android.py', str(dump), '--version', str(version), '--out', str(code),
                    '--experimental-arm32', '--code-only', '--in-process']
        pack_android.main(arm32_pin_sink=pins.append)
    finally:
        sys.argv = saved
    pin, = pins
    with receipt.open('xb') as stream:
        stream.write(pin)
        stream.flush()
        os.fsync(stream.fileno())


if __name__ == '__main__':
    _, source, update, dest, output = sys.argv
    prepare(Path(source), int(update), Path(dest), Path(output))
