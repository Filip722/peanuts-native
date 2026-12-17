// The ARM32 movie decoder's codecs on Android (movie_codec.h), over the host's own: H.264 on
// MediaCodec (plat/movie_avc_android.c), AAC on MediaCodec (android/aac_android.c), VP8 / VP9
// on libvpx with hle_movie.c's I420 → NV12 conversion. Only the callers are new here.
#include "movie_codec.h"
#include "../hle_movie_avc.h"
#include "../hle_movie_yuv.h"
#include "../android/aac_android.h"
#include "vpx/vp8dx.h"
#include "vpx/vpx_decoder.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct A32MovieCodec {
    int type, vpx_on, vpx_cs, b709, full;
    mavc *avc;
    maac *aac;
    uint8_t *asc;
    int asc_n, aac_failed;
    vpx_codec_ctx_t vpx;
    unsigned red;
};

A32MovieCodec *a32mc_open(int type) {
    if (type < A32MC_AVC || type > A32MC_AAC) return NULL;
    A32MovieCodec *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->type = type;
    if (type == A32MC_AVC) c->avc = mavc_new();
    return c;
}

void a32mc_free(A32MovieCodec *c) {
    if (!c) return;
    if (c->avc) mavc_free(c->avc);
    if (c->aac) maac_free(c->aac);
    if (c->vpx_on) vpx_codec_destroy(&c->vpx);
    free(c->asc);
    free(c);
}

void a32mc_config(A32MovieCodec *c, const char *key, const uint8_t *p, size_t n) {
    if (!c || !p || !n) return;
    if (c->type == A32MC_AVC) {
        if (!strcmp(key, "avcc")) mavc_avcc(c->avc, p, n);
        else mavc_param_sets(c->avc, p, n);
    } else if (c->type == A32MC_AAC && !strcmp(key, "csd-0") && n < 64) {
        free(c->asc);
        c->asc = malloc(n);
        if (c->asc) { memcpy(c->asc, p, n); c->asc_n = (int)n; }
    }
}

static int vpx_picture(A32MovieCodec *c, const uint8_t *p, int n, uint8_t *nv12, int w, int h) {
    if (!c->vpx_on) {
        long cpus = sysconf(_SC_NPROCESSORS_ONLN);
        vpx_codec_dec_cfg_t cfg = {.threads = cpus > 4 ? 4 : cpus > 0 ? (unsigned)cpus : 1, .w = (unsigned)w, .h = (unsigned)h};
        vpx_codec_iface_t *iface = c->type == A32MC_VP8 ? vpx_codec_vp8_dx() : vpx_codec_vp9_dx();
        if (vpx_codec_dec_init(&c->vpx, iface, &cfg, 0)) {
            if (!c->red++) fprintf(stderr, "[a32] movie: libvpx cannot open the decoder\n");
            return 0;
        }
        if (c->type == A32MC_VP9) vpx_codec_control(&c->vpx, VP9D_SET_ROW_MT, 1);
        c->vpx_on = 1;
    }
    if (vpx_codec_decode(&c->vpx, p, (unsigned)n, NULL, 0)) {
        if (!c->red++) fprintf(stderr, "[a32] movie: libvpx decode error: %s\n", vpx_codec_error(&c->vpx));
        return 0;
    }
    vpx_codec_iter_t it = NULL;
    vpx_image_t *im, *last = NULL;
    while ((im = vpx_codec_get_frame(&c->vpx, &it))) last = im;
    if (!last || last->fmt != VPX_IMG_FMT_I420) return 0;
    md_nv12(last, nv12, w, h);
    if (last->cs != VPX_CS_UNKNOWN) {
        c->b709 = last->cs == VPX_CS_BT_2020 ? 2 : last->cs == VPX_CS_BT_709;
        c->full = last->range == VPX_CR_FULL_RANGE;
        c->vpx_cs = 1;
    }
    return 1;
}

int a32mc_video(A32MovieCodec *c, const uint8_t *p, int n, int64_t pts, int flush, int take_only,
                uint8_t *nv12, int w, int h, int64_t *pts_out) {
    if (!c || !nv12) return 0;
    if (c->type == A32MC_AVC) {
        if (!take_only && p && n > 0 && mavc_decode(c->avc, p, n, pts) && !c->red++)
            fprintf(stderr, "[a32] movie: H.264 decode error (first case, %d bytes)\n", n);
        return mavc_take(c->avc, flush, nv12, w, h, pts_out);
    }
    if (take_only || !p || n <= 0) return 0;
    *pts_out = pts;
    return vpx_picture(c, p, n, nv12, w, h);
}

int a32mc_audio(A32MovieCodec *c, const uint8_t *p, int n, int64_t pts, int16_t *out, int max_vals,
                int *rate, int *ch) {
    if (!c || c->type != A32MC_AAC || !p || n <= 0) return 0;
    if (!c->aac && !c->aac_failed) {
        c->aac = maac_new(rate, ch, c->asc, c->asc_n);
        if (!c->aac) {
            c->aac_failed = 1;
            fprintf(stderr, "[a32] movie: the phone's AAC decoder refused the track (%d Hz, %d channels)\n", *rate, *ch);
        }
    }
    return c->aac ? maac_decode(c->aac, p, n, pts, out, max_vals) : 0;
}

void a32mc_drop(A32MovieCodec *c) {
    if (!c) return;
    if (c->avc) mavc_drop(c->avc);
}

int a32mc_colour(const A32MovieCodec *c, int *bt709, int *full) {
    if (!c) return 0;
    if (c->avc) return mavc_colour(c->avc, bt709, full);
    if (!c->vpx_cs) return 0;
    *bt709 = c->b709;
    *full = c->full;
    return 1;
}
