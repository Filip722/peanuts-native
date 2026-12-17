// nn::album::SaveScreenshot for ARM32 games: the picture (1280 x 720 RGBA8, linear) is written as
// a PNG under $HOME/album/<title>/ (title = the last part of DM_SAVE), never inside the game's
// save folder, which the game reads as its own file system. The PNG is stored uncompressed
// (deflate "stored" blocks), so nothing beyond libc is needed. Pikmin 3 Deluxe's camera fails
// its photo when the album refuses it.
#ifndef A32_ALBUM_PNG_H
#define A32_ALBUM_PNG_H

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

enum { A32_ALBUM_W = 1280, A32_ALBUM_H = 720 };

static inline uint32_t a32_png_crc(uint32_t crc, const uint8_t *p, size_t n) {
    static uint32_t table[256];
    if (!table[1])
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
    crc = ~crc;
    while (n--) crc = table[(crc ^ *p++) & 0xff] ^ (crc >> 8);
    return ~crc;
}

static inline void a32_png_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static inline int a32_png_chunk(FILE *f, const char *type, const uint8_t *data, uint32_t n) {
    uint8_t head[8];
    a32_png_be32(head, n);
    memcpy(head + 4, type, 4);
    uint32_t crc = a32_png_crc(a32_png_crc(0, head + 4, 4), data, n);
    uint8_t tail[4];
    a32_png_be32(tail, crc);
    return fwrite(head, 1, 8, f) == 8 && (!n || fwrite(data, 1, n, f) == n) && fwrite(tail, 1, 4, f) == 4;
}

// Writes rgba (w x h, 4 bytes a pixel, alpha dropped) as an RGB PNG. Returns 0 on success.
static inline int a32_album_png(const char *path, const uint8_t *rgba, unsigned w, unsigned h) {
    const size_t row = 1 + (size_t)w * 3, raw = row * h;
    const size_t blocks = (raw + 65534) / 65535;
    const size_t zn = 2 + raw + blocks * 5 + 4;
    uint8_t *z = malloc(zn), *line = malloc(row);
    FILE *f = z && line ? fopen(path, "wb") : NULL;
    int ok = f != NULL;
    if (ok) {
        size_t o = 0, left = raw, in_block = 0;
        uint32_t a = 1, b = 0;
        z[o++] = 0x78; z[o++] = 0x01;
        for (unsigned y = 0; y < h; ++y) {
            line[0] = 0; // filter: none
            for (unsigned x = 0; x < w; ++x) memcpy(line + 1 + x * 3, rgba + ((size_t)y * w + x) * 4, 3);
            for (size_t i = 0; i < row; ++i) {
                if (!in_block) {
                    size_t len = left < 65535 ? left : 65535;
                    z[o++] = len == left; // final block
                    z[o++] = (uint8_t)len; z[o++] = (uint8_t)(len >> 8);
                    z[o++] = (uint8_t)~len; z[o++] = (uint8_t)(~len >> 8);
                    in_block = len;
                }
                z[o++] = line[i];
                --in_block; --left;
                a = (a + line[i]) % 65521;
                b = (b + a) % 65521;
            }
        }
        a32_png_be32(z + o, (b << 16) | a);
        o += 4;
        static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
        uint8_t ihdr[13];
        a32_png_be32(ihdr, w);
        a32_png_be32(ihdr + 4, h);
        ihdr[8] = 8; ihdr[9] = 2; ihdr[10] = ihdr[11] = ihdr[12] = 0;
        ok = fwrite(sig, 1, 8, f) == 8 && a32_png_chunk(f, "IHDR", ihdr, 13) &&
             a32_png_chunk(f, "IDAT", z, (uint32_t)o) && a32_png_chunk(f, "IEND", NULL, 0);
        ok = fclose(f) == 0 && ok;
        if (!ok) remove(path);
    }
    free(z);
    free(line);
    return ok ? 0 : -1;
}

// The album folder: $HOME/album/<last part of DM_SAVE>. Creates it. Returns 0 on success.
static inline int a32_album_dir(char *out, size_t n) {
    const char *home = getenv("HOME"), *save = getenv("DM_SAVE");
    if (!home || !home[0]) return -1;
    const char *title = save && save[0] ? strrchr(save, '/') : NULL;
    title = title ? title + 1 : save && save[0] ? save : "unknown";
    if (!title[0]) title = "unknown";
    int k = snprintf(out, n, "%s/album", home);
    if (k < 0 || (size_t)k >= n || (mkdir(out, 0700) && errno != EEXIST)) return -1;
    k = snprintf(out, n, "%s/album/%s", home, title);
    if (k < 0 || (size_t)k >= n || (mkdir(out, 0700) && errno != EEXIST)) return -1;
    return 0;
}

// SaveScreenshot: image size 0 (1280 x 720) with at least 1280 x 720 x 4 bytes. Writes the PNG
// and puts its path in path. Returns 0 on success, -1 for a picture it does not take or a
// write that failed.
static inline int a32_album_save(const uint8_t *rgba, size_t n, int image_size, char *path, size_t path_n) {
    static unsigned serial;
    if (!rgba || image_size != 0 || n < (size_t)A32_ALBUM_W * A32_ALBUM_H * 4) return -1;
    char dir[480];
    if (a32_album_dir(dir, sizeof dir)) return -1;
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm);
    int k = snprintf(path, path_n, "%s/%s-%u.png", dir, stamp, ++serial);
    if (k < 0 || (size_t)k >= path_n) return -1;
    return a32_album_png(path, rgba, A32_ALBUM_W, A32_ALBUM_H);
}

#endif
