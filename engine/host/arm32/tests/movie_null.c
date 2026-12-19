// No codecs: for the host tests that link the runtime but not the movie decoder's own test.
#include "../movie_codec.h"

A32MovieCodec *a32mc_open(int type) { (void)type; return NULL; }
void a32mc_free(A32MovieCodec *c) { (void)c; }
void a32mc_config(A32MovieCodec *c, const char *key, const uint8_t *p, size_t n) { (void)c; (void)key; (void)p; (void)n; }
int a32mc_video(A32MovieCodec *c, const uint8_t *p, int n, int64_t pts, int flush, int take_only,
                uint8_t *nv12, int w, int h, int64_t *pts_out) {
    (void)c; (void)p; (void)n; (void)pts; (void)flush; (void)take_only; (void)nv12; (void)w; (void)h; (void)pts_out;
    return 0;
}
int a32mc_audio(A32MovieCodec *c, const uint8_t *p, int n, int64_t pts, int16_t *out, int max_vals, int *rate, int *ch) {
    (void)c; (void)p; (void)n; (void)pts; (void)out; (void)max_vals; (void)rate; (void)ch;
    return 0;
}
void a32mc_drop(A32MovieCodec *c) { (void)c; }
int a32mc_colour(const A32MovieCodec *c, int *bt709, int *full) { (void)c; (void)bt709; (void)full; return 0; }

// Prepared runtime fixtures link without vka_mem.c, which registers the guest window in the app.
void vka_a32_guest_window(uint8_t *base, size_t size);
void vka_a32_guest_window(uint8_t *base, size_t size) { (void)base; (void)size; }
