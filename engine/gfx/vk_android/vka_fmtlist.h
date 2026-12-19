// An image's format list (vka_tex.c img_create): the formats its views may take besides its own, free of Vulkan so the Mac's unit test
// (engine/host/tests/t_android_fmtlist.c) can check it. Formats are VkFormat values. One record, so an image remade in place (vka_tex_desc.c img_storage_upgrade, vka_tex.c img_own,
// img_rebase: the new VkImage swapped into the old vka_img) takes the new image's list whole with one assignment: the list is a property of the VkImage, and a record that
// kept the old image's list while the new one had more formats said "not listed" for a view the image could take. Ocarina of Time's 960x540 RGBA8 target, bound as an
// r32ui shader image, was remade with R32_UINT in its list on every bind and still read as unbound ("has no view of shape 0x81 (storage)")
#ifndef VKA_FMTLIST_H
#define VKA_FMTLIST_H
#include <stdint.h>
#include <stdlib.h>

enum { VKFL_MAX = 8 };   // learned formats one image takes at most (vka_tex_int.h VL_PER_IMAGE). Four were too few: EA SPORTS FC 27's 1440x816 RGBA8 target had R32_UINT, R32_SFLOAT, B10G11R11 and R16G16_SFLOAT before A2B10G10R10, which its compute pass binds as a shader image, so the remade image never listed it and the stores went nowhere
typedef struct {
    int any;                 // DM_VK_UBWC=0: MUTABLE_FORMAT without a list, views of any format
    uint32_t alt;            // the one other format its views may take (its sRGB twin), or 0 (VK_FORMAT_UNDEFINED)
    uint32_t x[VKFL_MAX];    // further formats: ones textures over the same memory were seen to view it in (vka_tex.c, learned view formats)
    int nx;
} vkfl;

// The learned pairs of the whole game, in insertion order. A busy game fills the first 64 across unrelated sizes. Keep
// the worst-case duplicate scan on loading a cache below 2.1 million comparisons (2048 * 2047 / 2), 40 KiB of pairs.
enum { VKA_FMTLIST_PAIRS = 2048 };
typedef struct { uint32_t a, b, w, h; uint8_t run; } vka_fmtlist_pair;   // run: only for this process (vka_tex_id_view_decl)
typedef struct { vka_fmtlist_pair *pairs; int count, capacity; } vka_fmtlist_table;
enum { VKA_FMTLIST_FULL = -2, VKA_FMTLIST_IMAGE_FULL = -1, VKA_FMTLIST_DUPLICATE = 0, VKA_FMTLIST_ADDED = 1 };
static inline int vka_fmtlist_learn(vka_fmtlist_table *t, vka_fmtlist_pair p) {
    int same = 0;
    for (int i = 0; i < t->count; i++) {
        const vka_fmtlist_pair *q = &t->pairs[i];
        if (q->a != p.a || q->w != p.w || q->h != p.h) continue;
        if (q->b == p.b) return VKA_FMTLIST_DUPLICATE;
        same++;
    }
    if (same >= VKFL_MAX) return VKA_FMTLIST_IMAGE_FULL;
    if (t->count == t->capacity) {
        if (t->capacity >= VKA_FMTLIST_PAIRS) return VKA_FMTLIST_FULL;
        int cap = t->capacity ? 2 * t->capacity : 64;
        vka_fmtlist_pair *pairs = realloc(t->pairs, (size_t)cap * sizeof *pairs);
        if (!pairs) return VKA_FMTLIST_FULL;
        t->pairs = pairs;
        t->capacity = cap;
    }
    t->pairs[t->count++] = p;
    return VKA_FMTLIST_ADDED;
}

// The list takes views in v (own: the image's own format)
static inline int vkfl_has(const vkfl *l, uint32_t own, uint32_t v) {
    if (!v) return 0;
    if (v == own || v == l->alt || l->any) return 1;
    for (int k = 0; k < l->nx && k < VKFL_MAX; k++) if (l->x[k] == v) return 1;
    return 0;
}
// The VkImageFormatListCreateInfo entries (own first, no 0 entry), at most 2 + VKFL_MAX in out; 0 = the image needs no list (views in its own format only)
static inline int vkfl_entries(const vkfl *l, uint32_t own, uint32_t *out) {
    if (!l->alt && !l->nx) return 0;
    int n = 0; out[n++] = own;
    if (l->alt) out[n++] = l->alt;
    for (int k = 0; k < l->nx && k < VKFL_MAX; k++) out[n++] = l->x[k];
    return n;
}
// The usage a view of the image takes (vka_tex_desc.c vka_view: VkImageViewUsageCreateInfo when it is less than the image's): the image's usage without storage when the
// view's format has no storage feature (an sRGB twin; RGB9E5 or R11G11B10 itself on an image whose storage use comes through a listed R32_UINT, EXTENDED_USAGE), and with
// it otherwise, whatever the view's format. Storage was left out of every view in another format than the image's own (when the only other format was the sRGB twin), so
// the R32_UINT views Ocarina of Time binds as shader images over RGB9E5, R11G11B10 and RGBA8 targets had no storage use: the compute pass that packs the scene into RGB9E5
// (a335c1db6270c355) wrote nothing on Adreno and the upscaler network sampled R11G11B10 bits as RGB9E5 (false colours). Values: VkImageUsageFlagBits / VkFormatFeatureFlagBits
enum { VKFL_USAGE_STORAGE = 0x8, VKFL_FEAT_STORAGE_IMAGE = 0x2 };
static inline uint32_t vkfl_view_usage(uint32_t img_usage, uint32_t view_feats) {
    return view_feats & VKFL_FEAT_STORAGE_IMAGE ? img_usage : img_usage & ~(uint32_t)VKFL_USAGE_STORAGE;
}
#endif
