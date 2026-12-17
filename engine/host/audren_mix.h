// PEANUTS: the audio renderer's CPU mixer, shared by the host's audren:u service for an SDK with no renderer of its own (hle_audren_svc.c) and the ARM32
// runtime's audren:u (arm32/audren_ipc.inc). It keeps a renderer's voices, channel resources, mixes and sink from its updates, and renders one frame of them to
// interleaved stereo PCM16 at 48000 Hz. The element layouts it reads are described at the top of hle_audren_svc.c.
// Guest memory: a wave buffer's data, its ADPCM context and a voice's ADPCM coefficients are looked up once, when an update brings them, through the core's
// resolve hook, which answers a host pointer to the whole range or NULL. A buffer whose data does not resolve is handed back at once as consumed and never read.
// A host that can take guest memory away while buffers are queued calls am_forget for the range first. Plain C, no host headers: the ARM32 tests build it as is.
// Locking is the caller's: every function here runs under the one lock that orders a renderer's updates against its render thread.
#pragma once
#include <stdint.h>

enum { AM_WB = 4, AM_FRAME_MAX = 1024, AM_MIXBUF = 24, AM_MIX_MAX = 32, AM_RES_MAX = 1024, AM_OUT_RATE = 48000, AM_DATA_MAX = 0x40000000,
       AM_IN_VRES = 0x70, AM_IN_VOICE = 0x170, AM_IN_MIX = 0x930, AM_IN_SINK = 0x140 };

// A wave buffer: its guest fields as the update gave them, and the host pointers resolved for its data and ADPCM context
typedef struct { uint64_t addr, size, ctx, ctxsz; int32_t start, end; uint8_t loop, eos; const uint8_t *data, *ctxp; } am_wb;
typedef struct {   // one voice: its parameters from the last update, and where the render thread is in its wave buffers
    uint8_t valid[AM_WB]; am_wb wb[AM_WB]; unsigned idx; double pos, pf; uint64_t played; uint32_t consumed;
    uint8_t use, play, fmt; uint32_t rate, nch, resid[6]; int32_t dest; float pitch, vol;
    int16_t coef[16]; int bufinit; int64_t dnext; int16_t d0, d1, h1, h2;   // the ADPCM decoder: the next sample to decode, the last two decoded, the history
    uint8_t warned;
    float bq[2][5];                          // the two biquads: b0 b1 b2 a1 a2, Q14 divided out (a1, a2 stored negated by the game)
    uint8_t bq_on[2]; float bqh[2][6][4];   // enable; per filter and channel the history x1 x2 y1 y2
} am_voice;
typedef struct { uint8_t use; int32_t id, dest; uint32_t nbuf, off; float vol, m[AM_MIXBUF][AM_MIXBUF]; } am_mix;
// A guest range [addr, addr + size) as host memory, or NULL when the host will not read it
typedef const uint8_t *(*am_resolve)(void *ctx, uint64_t addr, uint64_t size);
typedef struct {
    int32_t rate, samples;                   // the renderer's rate and samples a frame
    am_voice *v; int nv;                     // the voices, nv of them (the caller allocates)
    float (*res)[AM_MIXBUF];                 // channel resource volumes, AM_RES_MAX × 24 (the caller allocates)
    am_mix mix[AM_MIX_MAX]; int nmix;
    int sink_n; int8_t sink_in[6];
    am_resolve resolve; void *resolve_ctx;
    float mb[AM_MIXBUF][AM_FRAME_MAX], tmp[6][AM_FRAME_MAX];   // the mix buffers of a frame, a voice's decoded channels
} am_core;

// The update's elements, each section as the update lays it out
void am_channel_resources(am_core *c, const uint8_t *e, unsigned n);
// Voice i from its in-parameter vin; its out status (played samples, consumed buffers) into out (16 bytes). Returns 1 the first time the voice has a sample
// format that is not mixed (2 PCM16 and 6 ADPCM are), for the caller to report.
int am_voice_update(am_core *c, int i, const uint8_t *vin, uint8_t *out);
// n mixes. by_id 0: the update sends every mix, in order (they replace the previous set). by_id 1: only the mixes that changed (REV7's dirty-only mix update):
// each replaces the mix with its id, or takes a free slot. A mix's first buffer is the running sum of the buffer counts of the in-use mixes before it.
void am_mixes(am_core *c, const uint8_t *e, unsigned n, int by_id);
void am_sinks(am_core *c, const uint8_t *e, unsigned n);   // the first device sink in use
// One frame (c->samples samples at the renderer's rate) into out (interleaved stereo PCM16 at 48000 Hz, AM_FRAME_MAX frames at most); returns its frames
int am_render(am_core *c, int16_t *out);
// Guest memory [addr, addr + size) is going away: every queued wave buffer that reads from it is handed back as consumed and not read again
void am_forget(am_core *c, uint64_t addr, uint64_t size);
