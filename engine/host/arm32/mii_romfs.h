#pragma once
#include "../mii_model.h"
#include <stdlib.h>

// The guest SDK reads the host's MiiModel stand-in as a raw, one-directory
// RomFS. All sizes and paths are fixed by the host. No firmware is opened.
static uint8_t *mii_romfs(size_t *size) {
    static const char *const names[] = {
        "NXTextureLowLinear.dat", "NXTextureLowSRGB.dat",
        "NXTextureMidLinear.dat", "NXTextureMidSRGB.dat",
        "ShapeHigh.dat", "ShapeMid.dat"
    };
    enum { DATA = 512, COUNT = 6, BUCKETS = 7 };
    uint32_t end = DATA, table = 0;
    for (unsigned i = 0; i < COUNT; i++) {
        end += ((i < 4 ? MII_TEX_SIZE : MII_SHAPE_SIZE) + 15) & ~15u;
        table += 32 + ((strlen(names[i]) + 3) & ~3u);
    }
    const uint32_t dir_hash[] = {0, UINT32_MAX, UINT32_MAX};
    const uint32_t root[] = {0, UINT32_MAX, UINT32_MAX, 0, UINT32_MAX, 0};
    uint32_t buckets[BUCKETS];
    memset(buckets, 0xff, sizeof buckets);
    uint32_t dir = end + sizeof dir_hash, hash = dir + sizeof root, files = hash + sizeof buckets;
    uint64_t header[] = {sizeof(uint64_t) * 10, end, sizeof dir_hash, dir, sizeof root,
                         hash, sizeof buckets, files, table, DATA};
    uint8_t *image = calloc(1, files + table);
    if (!image) return NULL;
    memcpy(image, header, sizeof header);
    memcpy(image + end, dir_hash, sizeof dir_hash);
    memcpy(image + dir, root, sizeof root);
    uint32_t offset = 0, data = 0;
    for (unsigned i = 0; i < COUNT; i++) {
        uint32_t len = strlen(names[i]), next = offset + 32 + ((len + 3) & ~3u);
        uint32_t key = 123456789; // RomFS path hash with parent offset zero
        for (unsigned j = 0; j < len; j++)
            key = ((key >> 5) | (key << 27)) ^ (uint8_t)names[i][j];
        key %= BUCKETS;
        uint32_t bytes = i < 4 ? MII_TEX_SIZE : MII_SHAPE_SIZE;
        uint32_t entry[] = {0, next == table ? UINT32_MAX : next, data, 0, bytes, 0, buckets[key], len};
        memcpy(image + files + offset, entry, sizeof entry);
        memcpy(image + files + offset + sizeof entry, names[i], len);
        buckets[key] = offset;
        mii_fill(image + DATA + data, i < 4 ? 11 : 12);
        data += (bytes + 15) & ~15u;
        offset = next;
    }
    memcpy(image + hash, buckets, sizeof buckets);
    *size = files + table;
    return image;
}
