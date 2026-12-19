#pragma once
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

// The index of a uniform buffer descriptor can vary per vertex. Decorate the
// pointer used for the load so the driver does not pick one lane for the wave.
static inline uint32_t *guest_ubo_indices(const uint32_t *src, size_t *bytes) {
    enum { EXTENSION = 10, SHADER_NON_UNIFORM = 5301, UBO_NON_UNIFORM = 5306,
           ARRAY = 28, POINTER = 32, CONSTANT = 43, VARIABLE = 59, ACCESS = 65, IN_BOUNDS = 66,
           UNIFORM = 2, DECORATE = 71, MEMBER = 72, CAPABILITY = 17, ENTRY = 15, NON_UNIFORM = 5300 };
    size_t words = *bytes / 4;
    // Only Hagi's SPIR-V 1.0 modules. The SPIR-V universal limit on the ID bound is 0x3fffff.
    if (*bytes % 4 || words < 5 || src[0] != 0x07230203 || src[1] != 0x10000 || !src[3] || src[3] > 0x3fffff) return NULL;
    uint32_t bound = src[3];
    unsigned char *kind = calloc(bound, 1);
    if (!kind) return NULL;
    size_t caps = 5, anno = 0, num = 0;
    for (size_t i = 5; i < words;) {
        const uint32_t *p = src+i;
        unsigned n = *p >> 16, op = *p & 65535;
        if (!n || n > words-i) goto skip;
        if (op == ENTRY && n >= 3 && p[1] != 0) goto skip;
        if (op == CAPABILITY && n == 2 && p[1] == SHADER_NON_UNIFORM) goto skip;
        if (op == CAPABILITY) caps = i+n;
        if (op == DECORATE || op == MEMBER) anno = i+n;
        if (op == ARRAY && n == 4 && p[1] < bound) kind[p[1]] = ARRAY;
        if (op == POINTER && n == 4 && p[1] < bound && p[2] == UNIFORM && p[3] < bound && kind[p[3]] == ARRAY) kind[p[1]] = POINTER;
        if (op == VARIABLE && n >= 4 && p[1] < bound && p[2] < bound && kind[p[1]] == POINTER) kind[p[2]] = VARIABLE;
        if (op == CONSTANT && n >= 4 && p[2] < bound) kind[p[2]] = CONSTANT;
        if ((op == ACCESS || op == IN_BOUNDS) && n >= 5 && p[2] < bound && p[3] < bound && p[4] < bound &&
            kind[p[3]] == VARIABLE && kind[p[4]] != CONSTANT) {
            kind[p[2]] = ACCESS;
            num++;
        }
        i += n;
    }
    if (!num || anno < caps) goto skip;
    const char ext[] = "SPV_EXT_descriptor_indexing";
    size_t nw = (sizeof ext + 3)/4;
    uint32_t *dst = calloc(words+5+nw+3*num, 4);
    if (!dst) goto skip;
    memcpy(dst,src,4*caps);
    size_t j = caps;
    dst[j++] = 2u<<16 | CAPABILITY; dst[j++] = SHADER_NON_UNIFORM;
    dst[j++] = 2u<<16 | CAPABILITY; dst[j++] = UBO_NON_UNIFORM;
    dst[j++] = (1+nw)<<16 | EXTENSION;
    memcpy(dst+j,ext,sizeof ext); j += nw;
    memcpy(dst+j,src+caps,4*(anno-caps)); j += anno-caps;
    for (unsigned id = 1; id < bound; ++id) if (kind[id] == ACCESS) {
        dst[j++] = 3u<<16 | DECORATE; dst[j++] = id; dst[j++] = NON_UNIFORM;
    }
    memcpy(dst+j,src+anno,4*(words-anno));
    *bytes = 4*(j+words-anno);
    free(kind);
    return dst;
skip:
    free(kind);
    return NULL;
}
