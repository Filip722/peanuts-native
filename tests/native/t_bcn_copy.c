// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "vka_hal.h"

int main(void) {
    uint64_t r = 0, i = 0;
    /* 256x256: the bytes a BC3 / BC1 copy reads (not the 4 bytes a texel of the decoded image) */
    assert(vka_bcn_copy_span(16, 256, 256, 1, 0, 0, &r, &i) == 65536 && r == 1024 && i == 65536);
    assert(vka_bcn_copy_span(8, 256, 256, 1, 0, 0, &r, &i) == 32768 && r == 512);
    /* a 6x6 mip: 2x2 blocks */
    assert(vka_bcn_copy_span(8, 6, 6, 1, 0, 0, &r, &i) == 32);
    assert(vka_bcn_copy_span(16, 6, 6, 1, 0, 0, &r, &i) == 64);
    /* an 8x8 region */
    assert(vka_bcn_copy_span(16, 8, 8, 1, 0, 0, &r, &i) == 64);
    /* row stride set: the last row reads only its blocks */
    assert(vka_bcn_copy_span(16, 256, 256, 1, 4096, 0, &r, &i) == 4096ull * 63 + 1024 && r == 4096 &&
           i == 4096ull * 64);
    /* image stride set, 3 slices */
    assert(vka_bcn_copy_span(8, 16, 16, 3, 0, 1000, &r, &i) == 2000 + 32 * 3 + 32 && i == 1000);
    assert(vka_bcn_copy_span(8, 16, 16, 3, 0, 0, &r, &i) == 128 * 2 + 128);
    /* invalid: a row shorter than its blocks, empty regions */
    assert(vka_bcn_copy_span(16, 256, 256, 1, 512, 0, &r, &i) == 0);
    assert(vka_bcn_copy_span(8, 0, 4, 1, 0, 0, &r, &i) == 0);
    assert(vka_bcn_copy_span(8, 4, 4, 0, 0, 0, &r, &i) == 0);

    /* decode classes: sRGB = its UNORM twin, BC1 RGB = BC1 RGBA, every other format its own */
    for (int f = 0x41; f <= 0x44; f++)
        assert(vka_bcn_decode_class(f + 4) == vka_bcn_decode_class(f));
    assert(vka_bcn_decode_class(0x4E) == vka_bcn_decode_class(0x4D));
    assert(vka_bcn_decode_class(0x41) == vka_bcn_decode_class(0x42) &&
           vka_bcn_decode_class(0x45) == vka_bcn_decode_class(0x46));
    {
        const int own[] = {0x42, 0x43, 0x44, 0x49, 0x4A, 0x4B, 0x4C, 0x4D, 0x4F, 0x50};
        for (int a = 0; a < 10; a++)
            for (int b = 0; b < 10; b++)
                assert((vka_bcn_decode_class(own[a]) == vka_bcn_decode_class(own[b])) == (a == b));
    }

    /* BC1, two blocks (red, blue) and 16 bytes of padding per row; two slices 48 bytes apart */
    uint8_t src[96];
    memset(src, 0xEE, sizeof src);
    const uint8_t red[8] = {0x00, 0xF8, 0x1F, 0x00, 0, 0, 0, 0},
                  blue[8] = {0x00, 0xF8, 0x1F, 0x00, 0x55, 0x55, 0x55, 0x55};
    memcpy(src, red, 8);
    memcpy(src + 8, blue, 8);
    memcpy(src + 48, blue, 8);
    memcpy(src + 56, red, 8);
    /* a 6x3 level (the copy clamped to it): 7 texels a row so the spare one must stay */
    uint8_t dst[2][3 * 28];
    memset(dst, 0xAA, sizeof dst);
    for (int z = 0; z < 2; z++)
        assert(vka_bcn_fallback_decode(0x42, 6, 3, 1, src + z * 48, 32, dst[z], 28) == 1);
    for (int y = 0; y < 3; y++) {
        const uint8_t *a = dst[0] + y * 28, *b = dst[1] + y * 28;
        assert(a[0] == 255 && a[1] == 0 && a[2] == 0 && a[3] == 255);
        assert(a[20] == 0 && a[21] == 0 && a[22] == 255 && a[23] == 255);
        assert(a[24] == 0xAA && a[27] == 0xAA);
        assert(b[0] == 0 && b[2] == 255 && b[16] == 255 && b[18] == 0);
    }
    return 0;
}
