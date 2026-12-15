// The movie decoder for a 32-bit game (dm_guest_ptr4, Pikmin 3 Deluxe): movie::Decoder is 8 bytes (vtable and implementation pointers of 4, subsdk0+0x14a074), its client's DecoderEvents
// four 4-byte pointers, and every pointer the game's functions get is below 4 GB: the key strings and the input buffers too. No game data; arm64 Android, run on a device.
#include "../hle.h"
#undef HLE_FORCE
#define HLE_FORCE(mangled, why, ret, cname, ...) static ret cname(__VA_ARGS__)
#include "../hle_movie.c"
#include <assert.h>
#include <sys/mman.h>
#undef assert
#define assert(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
int dm_guest_ptr4 = 1;
static uint8_t *low; static size_t low_n;   // memory the 32-bit game can address
static void *low_get(size_t n) { void *p = low + low_n; low_n += (n + 15) & ~(size_t)15; assert(low_n <= 64u << 20); return p; }
static int below(const void *p) { return (uintptr_t)p < 0x100000000ull; }
void *(*dm_guest_low_alloc)(size_t) = low_get; void *(*dm_guest_low_map)(size_t) = low_get;
static void *code(const char *n) { return !strcmp(n, "_ZTVN5movie7DecoderE") ? (void *)(uintptr_t)0x1000 : NULL; }
void *(*dm_guest_code)(const char *) = code;
static void *signalled, *data; static size_t datacap; static int keys_low = 1, i32s;
static void g_signal(void *ev) { signalled = ev; }
static void g_set_data(void *b, void *p, size_t c) { (void)b; data = p; datacap = c; }
static void g_set_range(void *b, int o, int s) { (void)b; (void)o; (void)s; }
static void g_set_i32(void *md, const char *k, int v) { (void)md; (void)v; keys_low &= below(k); i32s++; }
static void g_set_rect(void *md, const char *k, int l, int t, int r, int b) { (void)md; (void)l; (void)t; (void)r; (void)b; keys_low &= below(k) && !strcmp(k, "crop"); }
static int g_find_i32(const void *md, const char *k, int *v) { (void)md; keys_low &= below(k); if (!strcmp(k, "channel-count")) *v = 2; else if (!strcmp(k, "sample-rate")) *v = 32000; else return 0; return 1; }
static int g_find_buf(const void *md, const char *k, void **b) { (void)md; (void)b; keys_low &= below(k); return 0; }
static void *g_none(const void *b) { (void)b; return NULL; }
void *guest_sym(const char *n) {
    static const struct { const char *part; void *fn; } f[] = {{"SignalEvent", g_signal}, {"SetDataAndCapacity", g_set_data}, {"SetRange", g_set_range}, {"SetInt32", g_set_i32}, {"SetRect", g_set_rect},
        {"FindInt32", g_find_i32}, {"FindBuffer", g_find_buf}, {"6Buffer4Data", g_none}, {"Capacity", g_none}, {"6Buffer4Size", g_none}};
    for (size_t i = 0; i < sizeof f / sizeof *f; i++) if (strstr(n, f[i].part)) return f[i].fn;
    return NULL;   // a vtable is data: guest_sym does not give it for a 32-bit game
}
uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec; }
__thread _Atomic int dm_host_work;
void dm_host_lock(pthread_mutex_t *m) { pthread_mutex_lock(m); }
void *dm_guest_thread_spawn(void (*fn)(void *), void *arg, int prio, size_t n) { (void)fn; (void)arg; (void)prio; (void)n; return NULL; }
void dm_host_helper_qos(plat_qos_t q) { (void)q; }
__typeof__(g_profile) g_profile;
// hle_movie_avc.c and android/aac_android.c: no picture or sound is decoded here
int mavc_colour(const mavc *a, int *bt709, int *full) { return 0; }
static int aac_samples; int maac_decode(maac *m, const uint8_t *p, int n, int64_t pts_us, int16_t *out, int max_vals) { return aac_samples < max_vals ? aac_samples : max_vals; }
maac *maac_new(int *rate, int *ch, const uint8_t *asc, int asc_n) { return (maac *)1; }
void mavc_avcc(mavc *a, const uint8_t *p, size_t n) { }
int mavc_decode(mavc *a, const uint8_t *p, int n, int64_t pts_us) { return 0; }
mavc *mavc_new(void) { return 0; }
void mavc_param_sets(mavc *a, const uint8_t *p, size_t n) { }
void mavc_set_rgba(mavc *a) { }
int mavc_take(mavc *a, int flush, uint8_t *nv12, int w, int h, int64_t *pts_us) { return 0; }
void mavc_drop(mavc *a) { }
void mavc_free(mavc *a) { (void)a; }
void maac_free(maac *a) { (void)a; }
int nvn_host_write_texture(const void *t, const void *s, int w, int h, size_t r, int *tw, int *th) { (void)t; (void)s; (void)w; (void)h; (void)r; (void)tw; (void)th; return -1; }
int nvn_host_signal_sync(void *s) { (void)s; return -1; }

int main(void) {
    low = mmap((void *)0x20000000, 64u << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); assert(low != MAP_FAILED && below(low + (64u << 20)));
    uint32_t *self = low_get(16); self[0] = self[1] = 0; self[2] = 0xAAAAAAAA; self[3] = 0xBBBBBBBB;
    h_movie_Decoder((void *)self, MD_TYPE_AAC, MD_FMT_PCM16, 1, 16);
    assert(self[0] == 0x1008);                                   // the vtable's functions, after two 4-byte words
    assert(self[1] && self[2] == 0xAAAAAAAA && self[3] == 0xBBBBBBBB);   // an 8-byte object: nothing past it
    void *md = low_get(16), *buf = low_get(16);
    assert(!h_movie_Configure((void *)self, md) && md_of((void *)self)->ch == 2 && md_of((void *)self)->rate == 32000);
    assert(!h_movie_OutFmt((void *)self, md) && i32s == 2 && keys_low);
    // an AAC track of 24 kHz or less with no AudioSpecificConfig may carry SBR the container does not name: the decoder then gives 2,048 samples a channel at twice the rate
    int *size = low_get(4), *mode = low_get(4);
    assert(!h_movie_OutSize((void *)self, size, mode) && *size == 1024 * 2 * 2);   // 32 kHz
    md_of((void *)self)->rate = 24000; assert(!h_movie_OutSize((void *)self, size, mode) && *size == 2048 * 2 * 2);
    aac_samples = 2048 * 2; assert(md_aac(md_of((void *)self), (const uint8_t *)"x", 1, 0) == 1 && md_of((void *)self)->out[0].bytes == 2048 * 2 * 2);   // the whole packet in one output
    md_of((void *)self)->type = MD_TYPE_AVC; md_of((void *)self)->w = md_of((void *)self)->h = 16;   // the video format's keys
    assert(!h_movie_OutFmt((void *)self, md) && keys_low);
    md_of((void *)self)->type = MD_TYPE_AAC;
    uint32_t *ev = low_get(16); uint8_t *e[4];
    for (int i = 0; i < 4; i++) { e[i] = low_get(64); ev[i] = (uint32_t)(uintptr_t)e[i]; }
    assert(!h_movie_RegEv((void *)self, (void *)ev));
    for (int i = 0; i < 4; i++) { signalled = NULL; md_event(md_of((void *)self), i); assert(signalled == e[i]); }
    for (int i = 0; i < MD_NIN; i++) { assert(!h_movie_GetIn((void *)self, i, buf)); assert(below((uint8_t *)data + MD_INCAP) && datacap == MD_INCAP); memset(data, i, 64); }
    size_t used = low_n;
    h_movie_DecD1((void *)self); assert(!self[1]);
    h_movie_Decoder((void *)self, MD_TYPE_AAC, MD_FMT_PCM16, 1, 16); assert(self[1] && low_n == used);   // the input buffers are used again
    h_movie_DecD1((void *)self);
    puts("movie decoder, 32-bit game: PASS");
    return 0;
}
