// Codecs for the ARM32 movie decoder (movie.c). On Android: movie_codec_android.c, over the
// host's existing decoders (H.264 on MediaCodec, VP8 / VP9 on libvpx, AAC on MediaCodec). The
// host tests use a deterministic fake (tests/movie.c).
#pragma once
#include <stddef.h>
#include <stdint.h>

enum { A32MC_AVC = 1, A32MC_VP8 = 2, A32MC_VP9 = 3, A32MC_AAC = 4 };
typedef struct A32MovieCodec A32MovieCodec;

A32MovieCodec *a32mc_open(int type);
void a32mc_free(A32MovieCodec *c);
// Codec-specific data from Configure: "csd-0" / "csd-1" (H.264 SPS / PPS, AAC AudioSpecificConfig)
// or "avcc" (an MP4 avcC box).
void a32mc_config(A32MovieCodec *c, const char *key, const uint8_t *p, size_t n);
// Video: decode one packet (none with take_only) and write the next picture as NV12 (stride w,
// plane height h); with flush every queued picture comes out in turn. 1 = a picture, its time
// in *pts_out.
int a32mc_video(A32MovieCodec *c, const uint8_t *p, int n, int64_t pts, int flush, int take_only,
                uint8_t *nv12, int w, int h, int64_t *pts_out);
// Audio: one AAC frame to interleaved PCM16, at most max_vals values; rate / ch from Configure,
// corrected from the stream. Returns the values written.
int a32mc_audio(A32MovieCodec *c, const uint8_t *p, int n, int64_t pts, int16_t *out, int max_vals,
                int *rate, int *ch);
// A flush or seek: queued pictures belong to the old position.
void a32mc_drop(A32MovieCodec *c);
// The colour space the stream declares: 1 with *bt709 (0 BT.601, 1 BT.709, 2 BT.2020) and *full.
int a32mc_colour(const A32MovieCodec *c, int *bt709, int *full);
