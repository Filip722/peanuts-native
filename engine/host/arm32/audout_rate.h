// Rate matching for an audout:u stream (audout_ipc.inc). The host's output plays at the device's
// true 48 kHz, but a game may feed a stream by its own frame clock: Pikmin 3 Deluxe's opening movie
// feeds audout once a game frame, and at 29.8 fps on a 59.60 Hz panel (the panel pacer) that is
// 0.67 % short. Its queue fell from 15 blocks to 2 over 77 s, and the last 30 s underran.
//
// Each appended buffer's queued fill (input frames not yet played) updates a smoothed level. The
// mean level over appends 9 to 40 is the target. Below it the stream plays up to 1 % slower,
// above it up to 1 % faster (0.015 per unit of relative error): a 0.67 % shortfall settles near
// 55 % of the target instead of running dry. Until the first nonzero correction, a buffer is
// copied unchanged; from then on every buffer is resampled (linear, its position carried from
// one buffer to the next, so the step is continuous). The game's buffers are released and
// counted by their own length. DM_A32_AOUT_RATE=0 turns it off.
#ifndef A32_AUDOUT_RATE_H
#define A32_AUDOUT_RATE_H
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum { AOUT_RATE_CH_MAX = 8, AOUT_RATE_FIRST = 8, AOUT_RATE_LAST = 40 };
#define AOUT_RATE_GAIN 0.015
#define AOUT_RATE_LIMIT 0.01

typedef struct {
    double level, target, sum, stretch, pos; // stretch > 0: plays slower (more output frames)
    unsigned appends, resampling, off;
    int16_t prev[AOUT_RATE_CH_MAX];
} AoutRate;

// Once per appended buffer, before it is queued: the input frames still queued on the output.
static inline void aout_rate_update(AoutRate *r, double queued) {
    if (r->off) return;
    r->level = r->appends ? 0.875 * r->level + 0.125 * queued : queued;
    ++r->appends;
    if (r->appends > AOUT_RATE_FIRST && r->appends <= AOUT_RATE_LAST) {
        r->sum += r->level;
        if (r->appends == AOUT_RATE_LAST) r->target = r->sum / (AOUT_RATE_LAST - AOUT_RATE_FIRST);
    }
    if (r->target <= 0) return;
    double s = AOUT_RATE_GAIN * (r->target - r->level) / r->target;
    r->stretch = s > AOUT_RATE_LIMIT ? AOUT_RATE_LIMIT : s < -AOUT_RATE_LIMIT ? -AOUT_RATE_LIMIT : s;
}

// The most output frames n input frames can give at any stretch.
static inline size_t aout_rate_max(size_t n) { return (size_t)((double)(n + 2) * (1.0 + AOUT_RATE_LIMIT)) + 2; }

// n interleaved frames of ch channels to out (room for aout_rate_max(n) frames); the frames written.
static inline size_t aout_rate_process(AoutRate *r, const int16_t *in, size_t n, unsigned ch, int16_t *out) {
    if (!n || !ch || ch > AOUT_RATE_CH_MAX) return 0;
    if (!r->resampling && r->stretch == 0) {
        memcpy(out, in, n * ch * sizeof *in);
        return n;
    }
    if (!r->resampling) { r->resampling = 1; r->pos = 0; }
    double step = 1.0 / (1.0 + r->stretch), p = r->pos, last = (double)n - 1.0;
    size_t m = 0;
    while (p < last) {
        double fl = floor(p);
        long i = (long)fl;
        double f = p - fl;
        const int16_t *a = i < 0 ? r->prev : in + (size_t)i * ch, *b = in + (size_t)(i + 1) * ch;
        for (unsigned c = 0; c < ch; ++c) {
            double v = a[c] + (b[c] - a[c]) * f;
            out[m * ch + c] = (int16_t)(v < 0 ? v - 0.5 : v + 0.5);
        }
        ++m;
        p += step;
    }
    r->pos = p - (double)n;
    memcpy(r->prev, in + (n - 1) * ch, ch * sizeof *in);
    return m;
}
#endif
