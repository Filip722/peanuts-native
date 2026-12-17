// PEANUTS: the audio renderer's CPU mixer (audren_mix.h), moved out of hle_audren_svc.c so the ARM32 runtime's audren:u mixes with the same code. The decoding,
// filtering and mixing are hle_audren_svc.c's as they were; guest memory is read through the pointers the core's resolve hook gave when the update brought it.
#include "audren_mix.h"
#include <math.h>
#include <string.h>

enum { WB = AM_WB, FRAME_MAX = AM_FRAME_MAX, MIXBUF = AM_MIXBUF, MIX_MAX = AM_MIX_MAX, RES_MAX = AM_RES_MAX, OUT_RATE = AM_OUT_RATE, DATA_MAX = AM_DATA_MAX,
       IN_VRES = AM_IN_VRES, IN_MIX = AM_IN_MIX, IN_SINK = AM_IN_SINK };

// ---------- decoding ----------
static float pcm16_at(const am_wb *w, unsigned nch, unsigned c, int64_t i) {
    uint64_t o = (uint64_t)i * nch + c;
    if (i < 0 || (o + 1) * 2 > w->size) return 0;
    int16_t v; memcpy(&v, w->data + o * 2, 2);
    return (float)v * (1.0f / 32768.0f);
}
static int adpcm_step(am_voice *s, const am_wb *w) {   // decodes sample s->dnext of the buffer (8-byte frames of 14 samples); 0 past the data
    int64_t f = s->dnext / 14; int k = (int)(s->dnext % 14);
    if (s->dnext < 0 || (uint64_t)(f + 1) * 8 > w->size) return 0;
    const uint8_t *fr = w->data + f * 8;
    int pred = (fr[0] >> 4) & 7, sc = fr[0] & 15, nib = fr[1 + k / 2]; nib = (k & 1) ? nib & 15 : nib >> 4; nib = (nib ^ 8) - 8;
    int x = nib * (1 << sc) * 2048 + 1024 + s->coef[2 * pred] * s->h1 + s->coef[2 * pred + 1] * s->h2; x >>= 11;
    int16_t o = (int16_t)(x > 32767 ? 32767 : x < -32768 ? -32768 : x);
    s->h2 = s->h1; s->h1 = o; s->d0 = s->d1; s->d1 = o; s->dnext++;
    return 1;
}
static float adpcm_at(const am_voice *s, int64_t i) { return i == s->dnext - 1 ? s->d1 * (1.0f / 32768.0f) : i == s->dnext - 2 ? s->d0 * (1.0f / 32768.0f) : 0; }
static int64_t wb_len(const am_voice *s, const am_wb *w) {   // samples of the buffer from its start sample, within its data
    int64_t have = s->fmt == 6 ? (int64_t)(w->size / 8) * 14 : (int64_t)(w->size / (2 * (uint64_t)(s->nch ? s->nch : 1)));   // (64-bit: a channel count of 0x80000000 from the game made the 32-bit product 0, a division by zero)
    int64_t e = w->end < have ? w->end : have;
    return e > w->start ? e - w->start : 0;
}
static void wb_begin(am_voice *s, const am_wb *w, int restart) {   // a buffer starts, or loops
    s->bufinit = 1; s->pos = 0;
    if (s->fmt != 6) return;
    s->dnext = (int64_t)(w->start / 14) * 14; s->d0 = s->d1 = 0;
    if (w->ctxsz >= 6 && w->ctxp && (restart || w->start > 0)) {   // the context is the history at a loop or mid-stream start; a stream's first buffer starts from the carried history
        int16_t c[3]; memcpy(c, w->ctxp, 6); s->h1 = c[1]; s->h2 = c[2];
    }
}
// PEANUTS(upstream-candidate): the voice biquads (LEGO CITY UNDERCOVER's low-pass), Q14 with a1/a2 stored negated
// Filters the channels x[c][0..n) of a voice with its enabled biquads, filter 0 then filter 1: y = b0 x + b1 x1 + b2 x2 + a1 y1 + a2 y2. A result that is not finite resets that filter's history and passes the input through.
static void voice_biquads(am_voice *s, float (*x)[FRAME_MAX], unsigned nch, int n) {
    for (int f = 0; f < 2; f++) {
        if (!s->bq_on[f]) continue;
        const float *k = s->bq[f];
        for (unsigned c = 0; c < nch; c++) {
            float *h = s->bqh[f][c];
            for (int j = 0; j < n; j++) {
                float xn = x[c][j];
                float y = k[0] * xn + k[1] * h[0] + k[2] * h[1] + k[3] * h[2] + k[4] * h[3];
                if (!isfinite(y)) { memset(h, 0, 4 * sizeof(float)); continue; }
                h[1] = h[0]; h[0] = xn; h[3] = h[2]; h[2] = y;
                x[c][j] = y;
            }
        }
    }
}
// Decodes one frame of a voice into r->tmp[ch][0..n) and moves it on; returns the number of channels decoded (0: silent)
static void voice_render(am_core *r, am_voice *s, int n) {
    unsigned nch = s->nch > 6 ? 6 : s->nch ? s->nch : 1;
    for (unsigned c = 0; c < nch; c++) memset(r->tmp[c], 0, (size_t)n * sizeof(float));
    double step = (double)(s->rate ? s->rate : (uint32_t)r->rate) / r->rate * s->pitch;
    for (int j = 0; j < n; j++) {
        int64_t len = 0; const am_wb *w = NULL;
        for (int guard = 0; guard < 2 * WB + 2; guard++) {
            if (!s->valid[s->idx]) {   // the next buffer in ring order, if any
                int k = 1; while (k < WB && !s->valid[(s->idx + k) % WB]) k++;
                if (k == WB) break;
                s->idx = (s->idx + k) % WB; s->bufinit = 0;
            }
            w = &s->wb[s->idx];
            if (!s->bufinit) wb_begin(s, w, 0);
            len = wb_len(s, w);
            if (s->pos < len) break;
            if (w->loop && len > 0) { wb_begin(s, w, 1); if (s->pos < len) break; }
            s->valid[s->idx] = 0; s->consumed++; s->idx = (s->idx + 1) % WB; s->bufinit = 0; w = NULL;
        }
        if (!w || !s->valid[s->idx] || s->pos >= len) break;   // nothing left to play: the rest of the frame is silent
        int64_t i0 = (int64_t)s->pos, i1 = i0 + 1 < len ? i0 + 1 : i0; float fr = (float)(s->pos - (double)i0);
        if (s->fmt == 6) {
            while (s->dnext <= w->start + i1) if (!adpcm_step(s, w)) break;
            float a = adpcm_at(s, w->start + i0), b = adpcm_at(s, w->start + i1);
            r->tmp[0][j] = a + (b - a) * fr;
        } else for (unsigned c = 0; c < nch; c++) {
            float a = pcm16_at(w, s->nch, c, w->start + i0), b = pcm16_at(w, s->nch, c, w->start + i1);
            r->tmp[c][j] = a + (b - a) * fr;
        }
        s->pos += step; s->pf += step; s->played = (uint64_t)s->pf;
    }
    voice_biquads(s, r->tmp, nch, n);
}
static am_mix *mix_by_id(am_core *r, int32_t id) {
    for (int k = 0; k < r->nmix; k++) if (r->mix[k].use && r->mix[k].id == id) return &r->mix[k];
    return NULL;
}
static int mix_depth(am_core *r, const am_mix *m) {   // hops to a mix with no destination
    int d = 0; for (const am_mix *x = m; x && d < MIX_MAX; d++) x = mix_by_id(r, x->dest);
    return d;
}
// One frame into out (audren_mix.h); r is the core
int am_render(am_core *r, int16_t *out) {
    int n = r->samples > FRAME_MAX ? FRAME_MAX : r->samples > 0 ? r->samples : 240;
    for (int b = 0; b < MIXBUF; b++) memset(r->mb[b], 0, (size_t)n * sizeof(float));
    for (int i = 0; i < r->nv; i++) {
        am_voice *s = &r->v[i];
        if (!s->use || s->play != 0 || (s->fmt != 2 && s->fmt != 6)) continue;
        voice_render(r, s, n);
        const am_mix *d = mix_by_id(r, s->dest);
        unsigned nch = s->nch > 6 ? 6 : s->nch ? s->nch : 1; if (s->fmt == 6) nch = 1;
        if (!d) continue;
        for (unsigned c = 0; c < nch; c++) {
            if (s->resid[c] >= RES_MAX) continue;
            const float *rv = r->res[s->resid[c]];
            for (uint32_t b = 0; b < d->nbuf && d->off + b < MIXBUF; b++) {
                float g = s->vol * rv[b]; if (g == 0) continue;
                float *dst = r->mb[d->off + b]; const float *src = r->tmp[c];
                for (int j = 0; j < n; j++) dst[j] += src[j] * g;
            }
        }
    }
    int dep[MIX_MAX], deepest = 0;   // each mix's depth, once a frame (the loop below asked mix_depth for every mix at every depth: up to 32 x 32 walks of 32 hops, 200 frames a second)
    for (int k = 0; k < r->nmix; k++) { dep[k] = mix_depth(r, &r->mix[k]); if (dep[k] > deepest) deepest = dep[k]; }
    for (int depth = deepest; depth >= 1; depth--)   // the submixes, the deepest first
        for (int k = 0; k < r->nmix; k++) {
            const am_mix *m = &r->mix[k]; am_mix *d;
            if (!m->use || dep[k] != depth || !(d = mix_by_id(r, m->dest))) continue;
            for (uint32_t s = 0; s < m->nbuf && m->off + s < MIXBUF; s++)
                for (uint32_t b = 0; b < d->nbuf && d->off + b < MIXBUF; b++) {
                    float g = m->vol * m->m[s][b]; if (g == 0) continue;
                    float *dst = r->mb[d->off + b]; const float *src = r->mb[m->off + s];
                    for (int j = 0; j < n; j++) dst[j] += src[j] * g;
                }
        }
    const am_mix *fin = mix_by_id(r, 0);
    float l[FRAME_MAX], rr[FRAME_MAX];
    memset(l, 0, (size_t)n * sizeof(float)); memset(rr, 0, (size_t)n * sizeof(float));
    if (fin && r->sink_n > 0) {
        float fv = fin->vol; const float *ch[6] = {0};
        for (int i = 0; i < r->sink_n && i < 6; i++) { int ix = r->sink_in[i]; if (ix >= 0 && (uint32_t)ix < fin->nbuf && fin->off + ix < MIXBUF) { ch[i] = r->mb[fin->off + ix]; } }
        for (int j = 0; j < n; j++) {
            float a = ch[0] ? ch[0][j] : 0, b = ch[1] ? ch[1][j] : (r->sink_n == 1 ? a : 0);
            if (r->sink_n >= 3) { float c = ch[2] ? ch[2][j] * 0.707f : 0; a += c; b += c; }
            if (r->sink_n >= 6) { a += ch[4] ? ch[4][j] * 0.707f : 0; b += ch[5] ? ch[5][j] * 0.707f : 0; }
            l[j] = a * fv; rr[j] = b * fv;
        }
    }
    int no = r->rate == OUT_RATE || r->rate <= 0 ? n : (int)((int64_t)n * OUT_RATE / r->rate); if (no > FRAME_MAX) no = FRAME_MAX;
    for (int j = 0; j < no; j++) {   // 48000 Hz output; another renderer rate is resampled linearly per block (open)
        float a, b;
        if (no == n) { a = l[j]; b = rr[j]; }
        else { float p = (float)j * (float)r->rate / OUT_RATE; int i0 = (int)p; int i1 = i0 + 1 < n ? i0 + 1 : i0; float f = p - (float)i0; a = l[i0] + (l[i1] - l[i0]) * f; b = rr[i0] + (rr[i1] - rr[i0]) * f; }
        a *= 32768.0f; b *= 32768.0f;
        out[2 * j] = (int16_t)(a > 32767 ? 32767 : a < -32768 ? -32768 : a);
        out[2 * j + 1] = (int16_t)(b > 32767 ? 32767 : b < -32768 ? -32768 : b);
    }
    return no;
}

// ---------- the update's elements ----------
void am_channel_resources(am_core *c, const uint8_t *ib, unsigned nres) {   // channel resources: 24 destination volumes each
    for (unsigned k = 0; k < nres; k++) {
        const uint8_t *e = ib + k * IN_VRES; uint32_t id; memcpy(&id, e, 4);
        if (id >= RES_MAX) continue;
        if (e[0x64]) memcpy(c->res[id], e + 4, sizeof c->res[id]); else memset(c->res[id], 0, sizeof c->res[id]);
    }
}
int am_voice_update(am_core *c, int i, const uint8_t *vin, uint8_t *out) {
    am_voice *s = &c->v[i];
    if (vin[8] || !vin[9]) { memset(s, 0, sizeof *s); if (!vin[9]) { memset(out, 0, 16); return 0; } }   // a new voice, or a free one
    s->use = vin[9]; s->play = vin[0xa]; s->fmt = vin[0xb];
    memcpy(&s->rate, vin + 0xc, 4); memcpy(&s->nch, vin + 0x18, 4); memcpy(&s->pitch, vin + 0x1c, 4); memcpy(&s->vol, vin + 0x20, 4);
    memcpy(&s->dest, vin + 0x58, 4); memcpy(s->resid, vin + 0x140, sizeof s->resid);
    if (!(s->pitch > 0 && s->pitch < 16)) s->pitch = 1;
    if (!(s->vol >= 0 && s->vol <= 16)) s->vol = 1;
    for (int f = 0; f < 2; f++) {   // the in-parameter's biquad[f]: enable, then b0 b1 b2 a1 a2 (s16 at +2..+0xb)
        const uint8_t *b = vin + 0x24 + 0xc * f; int16_t q[5]; memcpy(q, b + 2, sizeof q);
        uint8_t on = b[0] ? 1 : 0;
        if (on && !s->bq_on[f]) memset(s->bqh[f], 0, sizeof s->bqh[f]);   // switched on: its history starts again (a new voice was cleared above)
        s->bq_on[f] = on;
        for (int k = 0; k < 5; k++) s->bq[f][k] = q[k] * (1.0f / 16384.0f);
    }
    if (s->fmt == 6) {
        uint64_t ca, cs; memcpy(&ca, vin + 0x48, 8); memcpy(&cs, vin + 0x50, 8);
        const uint8_t *cp = ca && cs >= 0x20 ? c->resolve(c->resolve_ctx, ca, 0x20) : NULL;
        if (cp) memcpy(s->coef, cp, 0x20);
    }
    int warn = s->fmt != 2 && s->fmt != 6 && !s->warned++;
    for (int k = 0; k < WB; k++) {
        const uint8_t *wb = vin + 0x60 + 0x38 * k;
        if (wb[0x1a] || s->valid[k]) continue;   // already known
        am_wb *w = &s->wb[k];
        memcpy(&w->addr, wb, 8); memcpy(&w->size, wb + 8, 8); memcpy(&w->start, wb + 0x10, 4); memcpy(&w->end, wb + 0x14, 4);
        memcpy(&w->ctx, wb + 0x20, 8); memcpy(&w->ctxsz, wb + 0x28, 8); w->loop = wb[0x18]; w->eos = wb[0x19];
        w->data = w->ctxp = NULL;
        if (!w->addr && !w->size && w->end <= w->start) continue;   // an empty slot
        if (w->addr && w->size && w->size <= DATA_MAX && w->start >= 0 && w->end > w->start && (s->fmt == 2 || s->fmt == 6))
            w->data = c->resolve(c->resolve_ctx, w->addr, w->size);
        if (w->data) {
            if (w->ctxsz >= 6 && w->ctx) w->ctxp = c->resolve(c->resolve_ctx, w->ctx, 6);   // read when the buffer starts or loops
            if (!s->valid[s->idx]) s->idx = (unsigned)k;
            s->valid[k] = 1;
        }
        else s->consumed++;   // not playable (no data, an absurd size, a format not mixed, memory the host does not read): handed back at once
    }
    if (s->play == 1) {   // stopped: every buffer goes back, the count starts again
        for (int k = 0; k < WB; k++) if (s->valid[k]) { s->valid[k] = 0; s->consumed++; }
        s->played = 0; s->pf = 0; s->pos = 0; s->bufinit = 0;
    }
    memcpy(out, &s->played, 8); memcpy(out + 8, &s->consumed, 4); memset(out + 12, 0, 4);
    return warn;
}
static void mix_read(am_mix *m, const uint8_t *e) {
    m->use = e[0xc]; memcpy(&m->vol, e, 4); memcpy(&m->nbuf, e + 8, 4); memcpy(&m->id, e + 0x10, 4); memcpy(&m->dest, e + 0x924, 4);
    for (int s = 0; s < MIXBUF; s++) memcpy(m->m[s], e + 0x24 + s * 0x60, 0x60);
    if (m->nbuf > MIXBUF) m->nbuf = MIXBUF;
}
void am_mixes(am_core *c, const uint8_t *ib, unsigned nmx, int by_id) {
    if (!by_id) {
        c->nmix = nmx > MIX_MAX ? MIX_MAX : (int)nmx;
        for (int k = 0; k < c->nmix; k++) mix_read(&c->mix[k], ib + (size_t)k * IN_MIX);
    } else for (unsigned k = 0; k < nmx; k++) {
        const uint8_t *e = ib + (size_t)k * IN_MIX; int32_t id; memcpy(&id, e + 0x10, 4);
        int slot = 0;
        while (slot < c->nmix && c->mix[slot].id != id) slot++;
        if (slot == c->nmix) { if (c->nmix == MIX_MAX) continue; c->nmix++; }
        mix_read(&c->mix[slot], e);
    }
    uint32_t off = 0;
    for (int k = 0; k < c->nmix; k++) { c->mix[k].off = off; if (c->mix[k].use) off += c->mix[k].nbuf; }
}
void am_sinks(am_core *c, const uint8_t *ib, unsigned ns) {   // the first device sink in use
    c->sink_n = 0;
    for (unsigned k = 0; k < ns; k++) {
        const uint8_t *e = ib + (size_t)k * IN_SINK; uint32_t cnt;
        if (e[0] != 1 || !e[1]) continue;
        memcpy(&cnt, e + 0x120, 4); c->sink_n = cnt > 6 ? 6 : (int)cnt; memcpy(c->sink_in, e + 0x124, 6);
        break;
    }
}
static int overlaps(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) { return an && bn && a < b + bn && b < a + an; }
void am_forget(am_core *c, uint64_t addr, uint64_t size) {
    for (int i = 0; i < c->nv; i++) {
        am_voice *s = &c->v[i];
        for (int k = 0; k < WB; k++) {
            am_wb *w = &s->wb[k];
            if (w->ctxp && overlaps(w->ctx, 6, addr, size)) w->ctxp = NULL;
            if (!s->valid[k] || !overlaps(w->addr, w->size, addr, size)) continue;
            s->valid[k] = 0; s->consumed++; w->data = NULL;
            if (k == (int)s->idx) s->bufinit = 0;
        }
    }
}
