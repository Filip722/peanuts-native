// Synthetic linked image. Exercise only the new force pass and dispatch.
#include "bridges.h"
#define DM_ARM32_IMPL
#include "arm32.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "album_png.h"

static unsigned calls;
static void init(void) { ++calls; }
static unsigned demo(void) { return 42; }
static void *lookup(const char *name) {
    if (!strcmp(name, "nndiagStartup")) return (void *)init;
    if (!strcmp(name, "_ZN2nn2oe24IsInStoreDemoModeEnabledEv")) return (void *)demo;
    return NULL;
}
static void *missing(const char *name) { (void)name; return NULL; }

static int priority;
static void set_priority(int value) { priority = value; }
static unsigned access_mask(unsigned mask) { return mask ^ 0x55555555u; }
static const char *const fs_names[] = {
    "_ZN2nn2fs26SetPriorityOnCurrentThreadENS0_8PriorityE",
    "_ZN2nn2fs6detail18IsEnabledAccessLogEj",
    "_ZN2nn2fs6detail18IsEnabledAccessLogEv",
};
static void *fs_lookup(const char *name) {
    if (!strcmp(name, fs_names[0])) return (void *)set_priority;
    if (!strcmp(name, fs_names[1])) return (void *)access_mask;
    if (!strcmp(name, fs_names[2])) return (void *)demo;
    return NULL;
}

static void test_fs_bridges(void) {
    A32Set *set = calloc(1, sizeof *set + sizeof(Module));
    assert(set);
    set->count = 1;
    Module *m = set->modules;
    uint32_t data[256] = {0};
    m->data = (uint8_t *)data;
    m->tag[SYMTAB] = 64;
    m->tag[STRTAB] = 256;
    m->tag[JMPREL] = 512;
    m->tag[PLTRELSZ] = 3 * 8;
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t off = 1 + i * 72;
        strcpy((char *)m->data + 256 + off, fs_names[i]);
        data[20 + i * 4] = off;
        m->data[80 + i * 16 + 12] = 0x12;
        data[128 + i*2] = 768 + 4*i;
        data[129 + i*2] = ((i + 1) << 8) | 22;
    }
    A32Bindings bindings;
    assert(!a32_bind_forced(&bindings, set, fs_lookup) && bindings.count == 3);
    uint32_t regs[4] = {0xfffffffe, 2, 3, 4};
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t slot = (data[192+i] - ARM32_HLE_BASE) / 4;
        assert(a32_call_forced(&bindings, slot, regs));
        if (!i) assert(priority == -2 && regs[0] == 0xfffffffe);
        if (i == 1) assert(regs[0] == 0xaaaaaaab);
        if (i == 2) assert(regs[0] == 42);
        assert(regs[1] == 2 && regs[2] == 3 && regs[3] == 4);
    }
    free(set);
    puts("PASS filesystem priority and access log bindings, scalar argument and return ABI");
}

static _Alignas(16) uint8_t hid_mem[4096];
static void *hid_map(uint32_t addr, uint32_t bytes, int write) {
    (void)write;
    if (!addr || addr >= sizeof hid_mem || bytes > sizeof hid_mem - addr) return NULL;
    return hid_mem + addr;
}
static uint64_t hid_ids_n;
static uint32_t hid_ids_seen[2];
static float hid_fusion_a, hid_fusion_b;
static void mock_set_ids(const uint32_t *ids, uint64_t n) {
    hid_ids_n = n;
    for (uint64_t i = 0; i < n && i < 2; ++i) hid_ids_seen[i] = ids[i];
}
static int mock_npad_states(void *s, int n, const uint32_t *id) {
    assert(((uintptr_t)s & 7) == 0 && n == 2 && *id == 0x20);
    for (int i = 0; i < n; ++i) {
        uint8_t *e = (uint8_t *)s + 0x28 * i;
        memset(e, 0, 0x28);
        int64_t samp = 100 - i;
        uint64_t btn = 0x55aa;
        memcpy(e, &samp, 8);
        memcpy(e + 8, &btn, 8);
    }
    return n;
}
static void mock_touch16(void *s) {
    assert(((uintptr_t)s & 7) == 0);
    memset(s, 0, 0x10 + 0x28 * 16);
    int64_t samp = 777;
    memcpy(s, &samp, 8);
}
static void mock_fusion_set(const uint32_t *h, float a, float b) {
    assert(*h == 0x1234);
    hid_fusion_a = a; hid_fusion_b = b;
}
static uint8_t mock_led(const uint32_t *id) { return *id == 0 ? 1 : 3; }
static void mock_bind_ev(const uint32_t *id, void *ev, int clear) { (void)id; (void)ev; (void)clear; abort(); }
static const char *const hid_names[] = {
    "_ZN2nn3hid22SetSupportedNpadIdTypeEPKjj",
    "_ZN2nn3hid13GetNpadStatesEPNS0_17NpadHandheldStateEiRKj",
    "_ZN2nn3hid19GetTouchScreenStateILj16EEEvPNS0_16TouchScreenStateIXT_EEE",
    "_ZN2nn3hid32SetSixAxisSensorFusionParametersERKNS0_19SixAxisSensorHandleEff",
    "_ZN2nn3hid19GetPlayerLedPatternERKj",
    "_ZN2nn3hid27BindNpadStyleSetUpdateEventERKjPNS_2os15SystemEventTypeENS3_14EventClearModeE",
};
static void *hid_lookup(const char *name) {
    if (!strcmp(name, "_ZN2nn3hid22SetSupportedNpadIdTypeEPKjm")) return (void *)mock_set_ids;
    if (!strcmp(name, hid_names[1])) return (void *)mock_npad_states;
    if (!strcmp(name, "_ZN2nn3hid19GetTouchScreenStateILm16EEEvPNS0_16TouchScreenStateIXT_EEE")) return (void *)mock_touch16;
    if (!strcmp(name, hid_names[3])) return (void *)mock_fusion_set;
    if (!strcmp(name, hid_names[4])) return (void *)mock_led;
    if (!strcmp(name, hid_names[5])) return (void *)mock_bind_ev;
    return NULL;
}
static void test_hid_bridges(void) {
    A32Set *set = calloc(1, sizeof *set + sizeof(Module));
    assert(set);
    set->count = 1;
    Module *m = set->modules;
    uint32_t data[512] = {0};
    m->data = (uint8_t *)data;
    m->tag[SYMTAB] = 64;
    m->tag[STRTAB] = 512;
    m->tag[JMPREL] = 1536;
    m->tag[PLTRELSZ] = 6 * 8;
    uint32_t off = 1;
    for (unsigned i = 0; i < 6; ++i) {
        strcpy((char *)m->data + 512 + off, hid_names[i]);
        data[20 + i * 4] = off;
        off += (uint32_t)strlen(hid_names[i]) + 1;
        m->data[80 + i * 16 + 12] = 0x12;
        data[384 + i * 2] = 1792 + 4 * i;
        data[385 + i * 2] = ((i + 1) << 8) | 22;
    }
    A32Bindings b;
    assert(!a32_bind_forced(&b, set, hid_lookup) && b.count == 6);
    b.map = hid_map;
    uint32_t ids[2] = {0, 0x20};
    memcpy(hid_mem + 100, ids, sizeof ids);
    uint32_t r[4] = {100, 2, 0, 0};
    assert(a32_call_forced(&b, (data[448 + 0] - ARM32_HLE_BASE) / 4, r) == 1);
    assert(hid_ids_n == 2 && hid_ids_seen[0] == 0 && hid_ids_seen[1] == 0x20);
    // 4-byte-aligned guest output buffer (offset 204, NOT 8-byte aligned) must still pass 8B-aligned buffer to host.
    r[0] = 204; r[1] = 2; r[2] = 104; r[3] = 0;
    assert(a32_call_forced(&b, (data[448 + 1] - ARM32_HLE_BASE) / 4, r) == 1 && r[0] == 2);
    int64_t samp = 0; memcpy(&samp, hid_mem + 204, 8); assert(samp == 100);
    r[0] = 516;
    assert(a32_call_forced(&b, (data[448 + 2] - ARM32_HLE_BASE) / 4, r) == 1);
    memcpy(&samp, hid_mem + 516, 8); assert(samp == 777);
    uint32_t hval = 0x1234; memcpy(hid_mem + 120, &hval, 4);
    uint8_t vfp[16] = {0}; float fv[2] = {0.25f, 0.75f}; memcpy(vfp, fv, sizeof fv);
    r[0] = 120;
    assert(a32_call_forced_vfp(&b, (data[448 + 3] - ARM32_HLE_BASE) / 4, r, vfp) == 1);
    assert(hid_fusion_a == 0.25f && hid_fusion_b == 0.75f);
    r[0] = 100;
    assert(a32_call_forced(&b, (data[448 + 4] - ARM32_HLE_BASE) / 4, r) == 1 && r[0] == 1);
    r[0] = 100; r[1] = 140; r[2] = 1;
    assert(a32_call_forced(&b, (data[448 + 5] - ARM32_HLE_BASE) / 4, r) == A32_CALL_HID_EVENT);
    free(set);
    puts("PASS HID bridges, ARM32/ARM64 mangling, 4B-to-8B aligned state copy, VFP and style event");
}

static uint64_t mock_lang_make(int lang) {
    assert(lang == 1);
    char code[8] = "en-US";
    uint64_t v = 0;
    memcpy(&v, code, 8);
    return v;
}
static unsigned mock_lang_eq(const int32_t *lang, const char *code) {
    return *lang == 1 && !strncmp(code, "en-US", 8);
}
static uint32_t mock_open_pre(uint64_t *h) {
    assert(((uintptr_t)h & 7) == 0);
    h[0] = 0x1122334455667788ull;
    h[1] = 0x99aabbccddeeff00ull;
    h[2] = 0x55534552484e444cull;
    return 0;
}
static uint32_t mock_get_uid(uint64_t *out, const uint64_t *h) {
    assert(((uintptr_t)out & 7) == 0 && ((uintptr_t)h & 7) == 0);
    out[0] = h[0];
    out[1] = h[1];
    return 0;
}
static uint32_t mock_load_img(uint64_t *n, void *buf, uint64_t sz, const uint64_t *uid) {
    assert(((uintptr_t)uid & 7) == 0 && uid[0] == 0x1122334455667788ull && sz == 16);
    memset(buf, 0xab, 6);
    *n = 6;
    return 0;
}
static int64_t mock_user_diff(const uint8_t *a, const uint8_t *b) {
    assert(((uintptr_t)a & 7) == 0 && ((uintptr_t)b & 7) == 0);
    int64_t va = 0, vb = 0;
    memcpy(&va, a, 8);
    memcpy(&vb, b, 8);
    return (vb - va) * 1000000000ll;
}
static uint32_t mock_ip_cfg(uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d, uint32_t *e) {
    assert(a && !b && c && d && e);
    *a = 0; *c = 0; *d = 0; *e = 0;
    return 1;
}
static uint32_t mock_ac_ev(void *self, void *ev) { (void)self; (void)ev; abort(); }

static uint32_t mock_mii(void *self, int *out, void *buf, int n, int src) {
    assert(!self && n == 2 && src == 1);
    memset(buf, 0xab, 2 * 0x5c);
    *out = 2;
    return 0;
}

static const char *const sys_names[] = {
    "_ZN2nn8settings12LanguageCode4MakeENS0_8LanguageE",
    "_ZN2nn8settingseqERKNS0_8LanguageERKNS0_12LanguageCodeE",
    "_ZN2nn7account19OpenPreselectedUserEPNS0_10UserHandleE",
    "_ZN2nn7account9GetUserIdEPNS0_3UidERKNS0_10UserHandleE",
    "_ZN2nn7account16LoadProfileImageEPjPvjRKNS0_3UidE",
    "_ZN2nn4time48CalculateStandardUserSystemClockDifferenceByUserERKNS0_13ClockSnapshotES3_",
    "_ZN2nn4nifm22GetCurrentIpConfigInfoEP7in_addrS2_S2_S2_S2_",
    "_ZN2nn7account12AsyncContext14GetSystemEventEPNS_2os11SystemEventE",
    "_ZN2nn3mii8Database3GetEPiPNS0_15CharInfoElementEii",
};
static void *sys_lookup(const char *name) {
    if (!strcmp(name, sys_names[0])) return (void *)mock_lang_make;
    if (!strcmp(name, sys_names[1])) return (void *)mock_lang_eq;
    if (!strcmp(name, sys_names[2])) return (void *)mock_open_pre;
    if (!strcmp(name, sys_names[3])) return (void *)mock_get_uid;
    if (!strcmp(name, "_ZN2nn7account16LoadProfileImageEPmPvmRKNS0_3UidE")) return (void *)mock_load_img;
    if (!strcmp(name, sys_names[5])) return (void *)mock_user_diff;
    if (!strcmp(name, sys_names[6])) return (void *)mock_ip_cfg;
    if (!strcmp(name, sys_names[7])) return (void *)mock_ac_ev;
    if (!strcmp(name, sys_names[8])) return (void *)mock_mii;
    return NULL;
}
static void test_sys_bridges(void) {
    A32Set *set = calloc(1, sizeof *set + sizeof(Module));
    assert(set);
    set->count = 1;
    Module *m = set->modules;
    uint32_t data[1024] = {0};
    m->data = (uint8_t *)data;
    m->tag[SYMTAB] = 64;
    m->tag[STRTAB] = 512;
    m->tag[JMPREL] = 2048;
    m->tag[PLTRELSZ] = 9 * 8;
    uint32_t off = 1;
    for (unsigned i = 0; i < 9; ++i) {
        strcpy((char *)m->data + 512 + off, sys_names[i]);
        data[20 + i * 4] = off;
        off += (uint32_t)strlen(sys_names[i]) + 1;
        m->data[80 + i * 16 + 12] = 0x12;
        data[512 + i * 2] = 2560 + 4 * i;
        data[513 + i * 2] = ((i + 1) << 8) | 22;
    }
    A32Bindings b;
    assert(!a32_bind_forced(&b, set, sys_lookup) && b.count == 9);
    b.map = hid_map;
    memset(hid_mem, 0, sizeof hid_mem);
    uint32_t r[16] = {0};
    // 1) LanguageCode::Make (AAPCS32 sret at unaligned addr 101, preserves r0)
    r[0] = 101; r[1] = 1;
    assert(a32_call_forced(&b, (data[640 + 0] - ARM32_HLE_BASE) / 4, r) == 1 && r[0] == 101);
    assert(!memcmp(hid_mem + 101, "en-US\0\0\0", 8));
    // 2) operator==(Language, LanguageCode)
    int32_t lang = 1;
    memcpy(hid_mem + 120, &lang, 4);
    r[0] = 120; r[1] = 101;
    assert(a32_call_forced(&b, (data[640 + 1] - ARM32_HLE_BASE) / 4, r) == 1 && r[0] == 1);
    // 3) OpenPreselectedUser at 4B-aligned offset 204 (not 8B-aligned)
    r[0] = 204;
    assert(a32_call_forced(&b, (data[640 + 2] - ARM32_HLE_BASE) / 4, r) == 1 && r[0] == 0);
    // 4) GetUserId at 4B-aligned offset 244 from handle at 204
    r[0] = 244; r[1] = 204;
    assert(a32_call_forced(&b, (data[640 + 3] - ARM32_HLE_BASE) / 4, r) == 1 && r[0] == 0);
    uint64_t uid0 = 0; memcpy(&uid0, hid_mem + 244, 8);
    assert(uid0 == 0x1122334455667788ull);
    // 5) LoadProfileImage (32-bit size_t* out_n + ARM32 mangling EPjPvj -> EPmPvm)
    r[0] = 280; r[1] = 300; r[2] = 16; r[3] = 244;
    assert(a32_call_forced(&b, (data[640 + 4] - ARM32_HLE_BASE) / 4, r) == 1 && r[0] == 0);
    uint32_t got_n = 0; memcpy(&got_n, hid_mem + 280, 4);
    assert(got_n == 6 && hid_mem[300] == 0xab && hid_mem[305] == 0xab);
    // 6) CalculateStandardUserSystemClockDifferenceByUser (AAPCS32 sret 8B TimeSpan)
    int64_t s1 = 10, s2 = 15;
    memcpy(hid_mem + 516, &s1, 8);
    memcpy(hid_mem + 772, &s2, 8);
    r[0] = 404; r[1] = 516; r[2] = 772;
    assert(a32_call_forced(&b, (data[640 + 5] - ARM32_HLE_BASE) / 4, r) == 1 && r[0] == 404);
    int64_t diff = 0; memcpy(&diff, hid_mem + 404, 8);
    assert(diff == 5000000000ll);
    // 7) nifm::GetCurrentIpConfigInfo (5th pointer arg on guest stack [r13])
    uint32_t sentinel = 0xdeadbeefu;
    memcpy(hid_mem + 1000, &sentinel, 4);
    memcpy(hid_mem + 1004, &sentinel, 4);
    memcpy(hid_mem + 1008, &sentinel, 4);
    memcpy(hid_mem + 1012, &sentinel, 4);
    uint32_t e_addr = 1012;
    memcpy(hid_mem + 1200, &e_addr, 4);
    r[0] = 1000; r[1] = 0; r[2] = 1004; r[3] = 1008; r[13] = 1200;
    assert(a32_call_forced(&b, (data[640 + 6] - ARM32_HLE_BASE) / 4, r) == 1 && r[0] == 1);
    uint32_t z = 1; memcpy(&z, hid_mem + 1012, 4); assert(z == 0);
    // 8) AsyncContext::GetSystemEvent -> A32_CALL_SYS_EV_SIG
    r[0] = 1020; r[1] = 1024;
    assert(a32_call_forced(&b, (data[640 + 7] - ARM32_HLE_BASE) / 4, r) == A32_CALL_SYS_EV_SIG);
    // 9) Mii CharInfoElement array and stack source mask.
    uint32_t src = 1, slot = (data[648] - ARM32_HLE_BASE) / 4;
    memcpy(hid_mem + 1200, &src, 4);
    r[1] = 1000; r[2] = 4096 - 2 * 0x5c; r[3] = 2; r[13] = 1200;
    assert(a32_call_forced(&b, slot, r) == 1 && !r[0] && hid_mem[4095] == 0xab);
    memcpy(&z, hid_mem + 1000, 4);
    assert(z == 2);
    r[3] = 3;
    assert(a32_call_forced(&b, slot, r) == -1);
    free(set);
    puts("PASS system HLE bridges (settings/account/time/nifm sret, 4B->8B alignment, size_t and stack args)");
}

// nn::album::SaveScreenshot: a 1280 x 720 RGBA picture becomes a PNG under $HOME/album/<title>;
// a picture of another size, or DM_A32_ALBUM=0, gets the shared host's refusal.
static uint8_t *album_mem;
enum { ALBUM_PIC = 0x1000, ALBUM_MEM = 0x1000 + 1280 * 720 * 4 + 0x1000 };
static void *album_map(uint32_t addr, uint32_t bytes, int write) {
    (void)write;
    if (!addr || addr >= ALBUM_MEM || bytes > ALBUM_MEM - addr) return NULL;
    return album_mem + addr;
}
static unsigned album_refused;
static uint32_t mock_album_save7(const void *p, size_t n, int size, int report) {
    (void)p; (void)n; (void)size; (void)report;
    ++album_refused;
    return 0x1234;
}
static void *album_lookup(const char *name) {
    if (!strcmp(name, "_ZN2nn5album14SaveScreenshotEPKvmNS0_9ImageSizeENS0_17AlbumReportOptionE")) return (void *)mock_album_save7;
    return NULL;
}
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void test_album(void) {
    static const char name[] = "_ZN2nn5album14SaveScreenshotEPKvjNS0_9ImageSizeENS0_17AlbumReportOptionE";
    A32Set *set = calloc(1, sizeof *set + sizeof(Module));
    assert(set);
    set->count = 1;
    Module *m = set->modules;
    uint32_t data[1024] = {0};
    m->data = (uint8_t *)data;
    m->tag[SYMTAB] = 64;
    m->tag[STRTAB] = 512;
    m->tag[JMPREL] = 2048;
    m->tag[PLTRELSZ] = 8;
    strcpy((char *)m->data + 513, name);
    data[20] = 1;
    m->data[80 + 12] = 0x12;
    data[512] = 2560;
    data[513] = (1u << 8) | 22;
    A32Bindings b;
    assert(!a32_bind_forced(&b, set, album_lookup) && b.count == 1);
    album_mem = calloc(1, ALBUM_MEM);
    assert(album_mem);
    b.map = album_map;
    uint8_t *pic = album_mem + ALBUM_PIC;
    for (unsigned i = 0; i < 1280 * 720; ++i) {
        pic[i * 4] = (uint8_t)i; pic[i * 4 + 1] = (uint8_t)(i >> 8); pic[i * 4 + 2] = (uint8_t)(i >> 16); pic[i * 4 + 3] = 0x7f;
    }
    char home[] = "/tmp/a32-album-XXXXXX";
    assert(mkdtemp(home));
    setenv("HOME", home, 1);
    setenv("DM_SAVE", "/somewhere/saves/0100f4c009322000", 1);
    const uint32_t slot = (data[640] - ARM32_HLE_BASE) / 4;
    uint32_t r[16] = {0};
    r[0] = ALBUM_PIC; r[1] = 1280 * 720 * 4; r[2] = 0; r[3] = 1;
    assert(a32_call_forced(&b, slot, r) == 1 && r[0] == 0 && album_refused == 0);
    // Read the PNG back: signature, IHDR, stored deflate blocks, the pixels without alpha, CRCs
    char cmd[256];
    snprintf(cmd, sizeof cmd, "ls %s/album/0100f4c009322000/*.png", home);
    FILE *ls = popen(cmd, "r");
    char path[512] = {0};
    assert(ls && fgets(path, sizeof path, ls));
    pclose(ls);
    path[strcspn(path, "\n")] = 0;
    FILE *f = fopen(path, "rb");
    assert(f);
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    uint8_t *png = malloc((size_t)n);
    assert(png && fread(png, 1, (size_t)n, f) == (size_t)n);
    fclose(f);
    assert(!memcmp(png, "\x89PNG\r\n\x1a\n", 8));
    size_t o = 8, raw_n = 0;
    const size_t row = 1 + 1280 * 3;
    uint8_t *raw = malloc(row * 720);
    int ended = 0;
    while (!ended) {
        uint32_t len = be32(png + o);
        const uint8_t *type = png + o + 4, *d = png + o + 8;
        assert(be32(d + len) == a32_png_crc(a32_png_crc(0, type, 4), d, len));
        if (!memcmp(type, "IHDR", 4)) assert(be32(d) == 1280 && be32(d + 4) == 720 && d[8] == 8 && d[9] == 2);
        if (!memcmp(type, "IDAT", 4)) {
            assert(d[0] == 0x78 && d[1] == 0x01);
            size_t q = 2;
            for (;;) {
                unsigned final = d[q] & 1, bl = d[q + 1] | d[q + 2] << 8;
                assert((d[q] >> 1) == 0 && (uint16_t)~bl == (d[q + 3] | d[q + 4] << 8));
                memcpy(raw + raw_n, d + q + 5, bl);
                raw_n += bl;
                q += 5 + bl;
                if (final) break;
            }
            uint32_t a = 1, s2 = 0;
            for (size_t i = 0; i < raw_n; ++i) { a = (a + raw[i]) % 65521; s2 = (s2 + a) % 65521; }
            assert(be32(d + q) == ((s2 << 16) | a) && q + 4 == len);
        }
        ended = !memcmp(type, "IEND", 4);
        o += 12 + len;
    }
    assert(o == (size_t)n && raw_n == row * 720);
    for (unsigned y = 0; y < 720; ++y) {
        assert(raw[y * row] == 0);
        for (unsigned x = 0; x < 1280; ++x) assert(!memcmp(raw + y * row + 1 + x * 3, pic + (y * 1280 + x) * 4, 3));
    }
    free(raw);
    free(png);
    remove(path);
    // Too small a picture, another image size, or the switch off: the shared refusal
    r[0] = ALBUM_PIC; r[1] = 1280 * 720 * 4 - 4; r[2] = 0; r[3] = 1;
    assert(a32_call_forced(&b, slot, r) == 1 && r[0] == 0x1234 && album_refused == 1);
    r[0] = ALBUM_PIC; r[1] = 1280 * 720 * 4; r[2] = 1; r[3] = 1;
    assert(a32_call_forced(&b, slot, r) == 1 && r[0] == 0x1234 && album_refused == 2);
    setenv("DM_A32_ALBUM", "0", 1);
    r[0] = ALBUM_PIC; r[1] = 1280 * 720 * 4; r[2] = 0; r[3] = 1;
    assert(a32_call_forced(&b, slot, r) == 1 && r[0] == 0x1234 && album_refused == 3);
    unsetenv("DM_A32_ALBUM");
    snprintf(cmd, sizeof cmd, "rm -rf %s", home);
    assert(system(cmd) == 0);
    free(album_mem);
    free(set);
    puts("PASS nn::album::SaveScreenshot: a 1280 x 720 picture saved as a PNG outside the save folder; other sizes and DM_A32_ALBUM=0 refused");
}

int main(void) {
    test_fs_bridges();
    test_album();
    test_hid_bridges();
    test_sys_bridges();
    A32Set *set = calloc(1, sizeof *set + sizeof(Module));
    assert(set);
    set->count = 1;
    Module *m = set->modules;
    uint32_t image[256] = {0};
    m->data = (uint8_t *)image;
    m->tag[SYMTAB] = 64;
    m->tag[STRTAB] = 256;
    m->tag[REL] = 512;
    m->tag[RELSZ] = 8;
    m->tag[JMPREL] = 520;
    m->tag[PLTRELSZ] = 7 * 8;
    strcpy((char *)m->data + 257, "nndiagStartup");
    strcpy((char *)m->data + 280, "_ZN2nn2oe24IsInStoreDemoModeEnabledEv");
    strcpy((char *)m->data + 340, "unsupported");
    for (unsigned i = 0; i < 8; ++i) {
        unsigned sym = 1 + i;
        image[16 + sym * 4] = i == 1 ? 24 : i == 6 ? 84 : 1;
        uint8_t *s = m->data + 64 + sym * 16;
        s[12] = i == 2 ? 2 : i == 3 ? 0x11 : 0x12;
        s[13] = i == 4 ? 2 : 0;
        s[14] = 1; // even a defined SDK symbol can be overridden
        image[128 + 2*i] = 768 + 4*i;
        image[129 + 2*i] = (sym << 8) | (i == 0 ? 21 : i == 5 ? 2 : 22);
        image[192 + i] = 0x410000;
    }
    A32Bindings bindings;
    assert(a32_bind_forced(&bindings, set, missing) && image[192] == 0x410000);
    assert(!a32_bind_forced(&bindings, set, lookup) && bindings.count == 2);
    assert(image[192] == image[199] && image[192] != image[193]);
    for (unsigned i = 2; i <= 6; ++i) assert(image[192 + i] == 0x410000);
    uint32_t regs[4] = {1, 2, 3, 4};
    uint32_t slot = (image[192] - ARM32_HLE_BASE) / 4;
    assert(a32_call_forced(&bindings, slot, regs) && calls == 1 && regs[0] == 1);
    assert(a32_call_forced(&bindings, (image[193] - ARM32_HLE_BASE) / 4, regs));
    assert(regs[0] == 42 && regs[1] == 2 && regs[2] == 3 && regs[3] == 4);
    assert(!a32_call_forced(&bindings, 3, regs));
    assert(!a32_call_forced(&bindings, UINT32_MAX, regs));
    A32Bindings other = {0};
    assert(!a32_call_forced(&other, slot, regs));
    free(set);
    puts("PASS forced SDK calls, void and scalar ABI, missing targets, slot isolation and excluded relocations");
}
