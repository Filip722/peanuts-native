#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Make a local RomFS mod for the opening crowd in Pokémon Sword 1.3.2."""
# Opening crowd timing is documented in KM Editor’s 60 FPS patch notes:
# https://github.com/KotMatrosk1n/KM-Editor/wiki/60FPS-Patch#what-it-writes

import argparse
from collections import defaultdict
import hashlib
from pathlib import Path
import struct
import sys

import lz4.block

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "dm/tools"))
import nup  # noqa: E402

TITLE_ID = 0x0100ABF008968000
VERSION = 458752  # 1.3.2
MAIN_BUILD_ID = bytes.fromhex("a3b75bcd3311385aeed67fbeeb79cbb7bf02f471000000000000000000000000")
ARCHIVE = "bin/archive/demo/share/anime/a_pl0110.gfpak"
ARCHIVE_SHA256 = "b69676d6571f3ad8062e75c975240ef0500062b981cbef9781a85a029acdf006"
OPENING_CLIPS = {0xE46DE99F0E990642, 0xCD523A1B23139151}
MEMBER = struct.Struct("<HHIIIQ")


def read(data, code, offset):
    return struct.unpack_from("<" + code, data, offset)[0]


def field(data, table, slot):
    vtable = table - read(data, "i", table)
    entry = 4 + 2 * slot
    if entry + 2 > read(data, "H", vtable):
        return None
    relative = read(data, "H", vtable + entry)
    return table + relative if relative else None


def dereference(data, offset):
    return offset + read(data, "I", offset) if offset is not None else None


def tables_in_vector(data, vector):
    if vector is not None:
        for index in range(read(data, "I", vector)):
            yield dereference(data, vector + 4 + 4 * index)


def opening_tracks(data, root):
    materials = dereference(data, field(data, root, 2))
    entries = dereference(data, field(data, materials, 0))
    tracks = defaultdict(list)
    for material in tables_in_vector(data, entries):
        for slot in (2, 3):
            params = dereference(data, field(data, material, slot))
            for param in tables_in_vector(data, params):
                name = dereference(data, field(data, param, 0))
                if name is None or data[name + 4:name + 4 + read(data, "I", name)] != b"TranslateV0":
                    continue
                values = dereference(data, field(data, param, 2))
                reference = field(data, values, 0)
                vector = dereference(data, reference)
                if vector is not None and read(data, "I", vector) > 1:
                    tracks[vector].append(reference)
    return tracks


def repeat_samples(samples):
    """Keep each original float's bits at the even frame and hold it on the next frame."""
    words = [samples[i:i + 4] for i in range(0, len(samples), 4)]
    return struct.pack("<I", 2 * len(words) - 1) + b"".join(word * 2 for word in words[:-1]) + words[-1]


def retime_opening_clip(original):
    data = bytearray(original)
    root = read(data, "I", 0)
    info = dereference(data, field(data, root, 0))
    frames_at = field(data, info, 1)
    rate_at = field(data, info, 2)
    frames = read(data, "I", frames_at)
    for vector, references in opening_tracks(data, root).items():
        samples = data[vector + 4:vector + 4 + frames * 4]
        new_vector = len(data)
        data.extend(repeat_samples(samples))
        for reference in references:
            struct.pack_into("<I", data, reference, new_vector - reference)
    # Double the sampling rate and the span, preserving the clip's elapsed length.
    struct.pack_into("<I", data, frames_at, 2 * frames - 1)
    struct.pack_into("<I", data, rate_at, 60)
    return data


def retime_archive(original):
    if hashlib.sha256(original).hexdigest() != ARCHIVE_SHA256:
        raise ValueError("The opening archive does not match the verified Sword 1.3.2 archive.")
    # The hash gates this exact GFPAK layout. Keep the original table and archive
    # entries, and point only the two crowd entries at their new LZ4 blocks.
    table = read(original, "Q", 0x18)
    folder = read(original, "Q", 0x28)
    data = bytearray(original)
    for entry in range(read(original, "I", folder + 8)):
        clip_hash, index = struct.unpack_from("<QI", original, folder + 16 + 16 * entry)
        if clip_hash not in OPENING_CLIPS:
            continue
        record = table + MEMBER.size * index
        level, codec, size, stored, pad, offset = MEMBER.unpack_from(original, record)
        clip = lz4.block.decompress(original[offset:offset + stored], uncompressed_size=size)
        retimed = retime_opening_clip(clip)
        compressed = lz4.block.compress(retimed, store_size=False)
        data.extend(b"\0" * (-len(data) % 16))
        MEMBER.pack_into(data, record, level, codec, len(retimed), len(compressed), pad, len(data))
        data.extend(compressed)
    return data


def opening_archive(source):
    image = nup.Nup(source)
    update = image.select(f"update/{VERSION}")
    if update.title_id not in (TITLE_ID, TITLE_ID | 0x800):
        raise ValueError("Choose a built Pokémon Sword 1.3.2 .nup.")
    prefix = f"update/{VERSION}"
    with image.open(image.find(f"{prefix}/exefs/main")) as main:
        header = main.read(0x60)
    if header[:4] != b"NSO0" or header[0x40:0x60] != MAIN_BUILD_ID:
        raise ValueError("This Sword executable build does not match the verified 1.3.2 build.")
    return image.read(image.find(f"{prefix}/romfs/{ARCHIVE}"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="Pokémon Sword 1.3.2 .nup")
    parser.add_argument("output", type=Path, help="Directory for the locally generated mod")
    args = parser.parse_args()
    destination = args.output / "romfs" / ARCHIVE
    try:
        patch = retime_archive(opening_archive(args.source))
        destination.parent.mkdir(parents=True, exist_ok=True)
        out = destination.open("xb")
        try:
            with out:
                out.write(patch)
        except OSError:
            destination.unlink(missing_ok=True)
            raise
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")
    print(f"Opening crowd mod written to {args.output}")


if __name__ == "__main__":
    main()
