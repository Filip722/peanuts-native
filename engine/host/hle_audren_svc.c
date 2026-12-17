// PEANUTS(upstream-candidate): the audio renderer service (audren:u) for an SDK with no renderer of its own, with its own CPU mixer.
// SDK 1.3.1 (LEGO CITY UNDERCOVER, sdk 9f841a65…) links only the renderer's IPC client: no AudioRendererManagerImpl, no ExecuteAudioRendererRendering, so the host cannot run the
// SDK's renderer on the CPU as it does for every later SDK (hle_audren.c). Its client connects to audren:u through sm, which the host answers here (hle_sf.c sf_serving), and keeps
// all of its own work: it builds each update's input and checks every byte count of the output. This service answers as Horizon's does and mixes the voices itself:
//   · IAudioRendererManager: 0 OpenAudioRenderer (the parameter, the work buffer as transfer memory) → an IAudioRenderer (a domain object or a session), 1 GetWorkBufferSize → u64,
//     2 GetAudioDeviceService → an object whose requests all succeed with nothing (the SDK's device calls are taken over at their API, hle_audren.c);
//   · IAudioRenderer: 0 GetSampleRate, 1 GetSampleCount, 2 GetMixBufferCount, 3 GetState (0 started, 1 stopped), 4 RequestUpdate, 5 Start, 6 Stop, 7 QuerySystemEvent (a copy of the
//     renderer event's read end), 8 / 9 Set / GetRenderingTimeLimit. A render thread (ren_tick) renders one frame (samples a frame, 240 at 48000 Hz = 5 ms) every 5 ms while the
//     renderer is started, queues it on the host's PCM output (dm_pcmout_*, as hle_audren.c's render_main) and signals the event.
// RequestUpdate, as SDK 1.3.1's client builds and reads it (RequestUpdateAudioRenderer, sdk+0x1617d0): a 0x40-byte header each way. Input header +0 revision, +4 behavior, +8 memory
// pools, +0xc voices, +0x10 voice channel resources, +0x14 effects, +0x18 mixes, +0x1c sinks, +0x20 performance, +0x24 splitter, +0x3c total (sizes in bytes); the sections follow in
// the order behavior, memory pools, voice channel resources, voices, effects, splitter, mixes, sinks, performance. Elements, each read from the SDK's writers (peanuts-docs/reference/audio.md):
//   memory pool 0x20 (+0 address, +8 size, +0x10 state);
//   voice 0x170 (UpdateVoiceInParameter, sdk+0x15f684): +8 new, +9 in use, +0xa play state 0 started / 1 stopped / 2 paused, +0xb sample format (2 PCM16, 6 ADPCM), +0xc sample rate,
//     +0x18 channels, +0x1c pitch, +0x20 volume, +0x24 two biquads (0xc each), +0x48 / +0x50 ADPCM coefficients (address, size), +0x58 destination mix id, +0x140 six channel resource
//     ids, wave buffers from +0x60, 0x38 each: +0 address, +8 size, +0x10 start and +0x14 end sample, +0x18 loop, +0x19 end of stream, +0x1a sent to the server (the client sets it for
//     every slot once it has read an output: a slot it has not marked is a buffer appended since), +0x20 / +0x28 ADPCM context address and size (six bytes: predictor and scale, two
//     history samples);
//   voice channel resource 0x70 (sdk+0x15f840): +0 id, +4 24 volumes (one per destination mix buffer), +0x64 in use;
//   mix 0x930 (a copy of the SDK's MixInfo): +0 volume, +4 rate, +8 buffer count, +0xc in use, +0x10 id (the final mix 0), +0x24 24 × 24 volumes (source buffer × 0x60 + destination ×
//     4), +0x924 destination mix id; there is no buffer offset in it: a mix's first buffer is the sum of the buffer counts of the mixes before it (the final mix first);
//   sink 0x140 (SinkInfo::StoreInParameter, sdk+0x15d4f8): +0 type (1 device), +1 in use, +0x20 name, +0x120 input count (at most 6), +0x124 input buffer indices of the final mix;
//   effect 0xc0 (the game uses none; ignored).
// Output header +4 behavior (0xb0), +8 memory pools (0x10 each: +0 state), +0xc voices (0x10 each: u64 played samples, u32 wave buffers consumed, u32 drops), +0x14 effects (0x10
// each), +0x1c sinks (0x20 each), +0x20 performance (0x10), +0x3c total, which must equal the client's output buffer (sdk+0x161b30); the sections follow in the order memory pools,
// voices, effects, sinks, performance, behavior (MemoryPoolManager / VoiceInfoManager / EffectManager / SinkManager / PerformanceBufferManager / BehaviorManager UpdateOutStatus).
// A memory pool asked to attach (4) is attached (5), one asked to detach (2) detached (3).
// Rendering (audren_mix.c am_render, shared with the ARM32 runtime's audren:u): the voices' PCM16 or DSP-ADPCM wave buffers are decoded and resampled (linear, voice rate / renderer rate × pitch), run through the voice's two biquad filters, scaled by the voice volume and each
// channel resource's destination volumes, added into the destination mix's buffers; the submixes are added into their destinations through their volume matrices, and the sink's
// input buffers of the final mix are downmixed to stereo (L = FL + 0.707 FC + 0.707 BL, R = FR + 0.707 FC + 0.707 BR, no LFE) and clamped to PCM16. The voices' played samples and
// consumed wave buffers come from this rendering, so the game's GetReleasedWaveBuffer and played sample counts move as on a console; a stopped voice gives back all its buffers.
// Open: effects, splitters and the performance buffer are ignored; a renderer rate other than 48000 is only
// linearly resampled per block (peanuts-docs/reference/audio.md "An SDK with no renderer of its own")
#include "hle.h"
#include "audren_mix.h"   // the mixer itself, shared with the ARM32 runtime's audren:u
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>

void *dm_pcmout_open(int ch);
void dm_pcmout_close(void *k);
void dm_pcmout_start(void *k);
int dm_pcmout_append(void *k, void *b);
void *dm_pcmout_released(void *k);
void dm_pcmout_wait(void *k, int ms);

enum { REN_MAX = 4, VOICE_MAX = 1024, WB = AM_WB, IN_POOL = 0x20, IN_VOICE = AM_IN_VOICE, IN_EFFECT = 0xc0, IN_SINK = AM_IN_SINK, IN_VRES = AM_IN_VRES, IN_MIX = AM_IN_MIX,
       OUT_BEHAVIOR = 0xb0, OUT_PERF = 0x10, FRAME_NS = 5000000, FRAME_MAX = AM_FRAME_MAX, NBUF = 8, MIXBUF = AM_MIXBUF, MIX_MAX = AM_MIX_MAX, RES_MAX = AM_RES_MAX,
       OUT_RATE = AM_OUT_RATE };
typedef struct { void *ptr; uint64_t cap, size; } gbuf;   // same as hle_audren.c's
typedef am_wb rwb; typedef am_voice vstate; typedef am_mix rmix;
typedef struct {
    int used, slot, kind;                    // kind 1 renderer, 2 audio device object
    unsigned obj;
    int32_t mixbufs, voices;
    uint32_t ev_r, ev_w, limit;
    _Atomic int open, started;
    _Atomic uint64_t frames;
    pthread_t tick; int ticking;
    pthread_mutex_t mu;                      // the mixer: RequestUpdate writes it, the render thread reads it (never held across the output's wait)
    am_core mx;                              // its rate and samples a frame, voices, channel resources, mixes and sink (audren_mix.h)
    int logged;
    int16_t pcm[NBUF][FRAME_MAX * 2]; gbuf bufs[NBUF];   // the blocks its output plays from (the output keeps the pointer until the block is released)
} ren_t;
static ren_t g_ren[REN_MAX * 2];
Result dm_audren_serve(sf_req *q);
static pthread_mutex_t g_ren_mu = PTHREAD_MUTEX_INITIALIZER;

int dm_audren_served(void) {   // the SDK has no renderer of its own (hle_audren.c runs the SDK's on the CPU otherwise)
    static int v = -1;
    if (v < 0) v = !guest_sym("_ZN2nn5audio6server24AudioRendererManagerImpl17AudioRendererImpl29ExecuteAudioRendererRenderingEv")
                && !guest_sym("_ZN2nn5audio6server17AudioRenderSystem29ExecuteAudioRendererRenderingEv");
    return v;
}

static ren_t *ren_find(int slot, unsigned obj) {
    for (int i = 0; i < REN_MAX * 2; i++) if (g_ren[i].used && g_ren[i].slot == slot && g_ren[i].obj == obj) return &g_ren[i];
    return NULL;
}
static ren_t *ren_new(int slot, unsigned obj, int kind) {
    for (int i = 0; i < REN_MAX * 2; i++) if (!g_ren[i].used) { memset(&g_ren[i], 0, sizeof g_ren[i]); g_ren[i].used = 1; g_ren[i].slot = slot; g_ren[i].obj = obj; g_ren[i].kind = kind; return &g_ren[i]; }
    return NULL;
}

// The game's addresses are the host's own here: every one resolves to itself (audren_mix.h)
static const uint8_t *host_mem(void *ctx, uint64_t addr, uint64_t size) { (void)ctx; (void)size; return (const uint8_t *)(uintptr_t)addr; }

// ---------- the render thread ----------
// One block per 5 ms by the clock (0.5 % fast, so the output's queue fills in the end and the output paces the thread), as hle_audren.c's render_main
static void *ren_tick(void *arg) {
    ren_t *r = arg;
    void *out = dm_pcmout_open(2);
    gbuf *free_list[NBUF]; int nfree = NBUF;
    for (int i = 0; i < NBUF; i++) { r->bufs[i] = (gbuf){r->pcm[i], sizeof r->pcm[i], 0}; free_list[i] = &r->bufs[i]; }
    dm_pcmout_start(out);
    uint64_t next = now_ns(); int was = 0, rate_logged = 0;
    while (atomic_load(&r->open)) {
        if (!atomic_load(&r->started)) { was = 0; struct timespec ts = {0, FRAME_NS}; nanosleep(&ts, NULL); continue; }
        if (!was) { next = now_ns(); was = 1; }
        int held = 0;
        while (!nfree) {   // wait for the output to hand a block back
            gbuf *b = dm_pcmout_released(out);
            if (b) { free_list[nfree++] = b; break; }
            held = 1; dm_pcmout_wait(out, 10);
            if (!atomic_load(&r->open)) break;
        }
        if (!nfree) break;
        uint64_t t = now_ns();
        if (t > next + (uint64_t)FRAME_NS * NBUF) next = t;
        else if (held && t > next) next = t;
        else if (next > t) { struct timespec ts = {(time_t)((next - t) / 1000000000ull), (long)((next - t) % 1000000000ull)}; nanosleep(&ts, NULL); }
        next += FRAME_NS - FRAME_NS / 200;
        gbuf *b = free_list[--nfree];
        pthread_mutex_lock(&r->mu);
        int n = am_render(&r->mx, (int16_t *)b->ptr);
        pthread_mutex_unlock(&r->mu);
        b->size = (uint64_t)n * 4;
        if (!dm_pcmout_append(out, b)) free_list[nfree++] = b;
        if (r->mx.rate != OUT_RATE && !rate_logged++) LOG("[RED] audren: the renderer runs at %d Hz; its blocks are resampled linearly per block to %d Hz", r->mx.rate, OUT_RATE);
        atomic_fetch_add(&r->frames, 1);
        if (r->ev_w) hle_signal_event_handle(r->ev_w);
    }
    dm_pcmout_close(out);
    return NULL;
}
static void ren_close(ren_t *r) {
    if (r->kind == 1) {
        atomic_store(&r->open, 0);
        if (r->ticking) pthread_join(r->tick, NULL);
        LOG("audren: renderer closed (%llu frames)", (unsigned long long)atomic_load(&r->frames));
    }
    free(r->mx.v); free(r->mx.res); r->mx.v = NULL; r->mx.res = NULL; r->used = 0;
}

static Result open_renderer(sf_req *q) {
    if (q->nin < 0x20) { LOG("[RED] audren: OpenAudioRenderer with %zu bytes of arguments", q->nin); return RES_FAIL; }
    const int32_t *p = (const int32_t *)q->in;
    pthread_mutex_lock(&g_ren_mu);
    unsigned obj = q->domain ? sf_new_object(q->slot) : 0;
    uint32_t sess = q->domain ? 0 : sf_new_session("audren:r", dm_audren_serve);
    ren_t *r = ren_new(q->domain ? q->slot : sf_session_slot(sess), obj, 1);
    if (!r) { pthread_mutex_unlock(&g_ren_mu); LOG("[RED] audren: more than %d renderers open", REN_MAX); return RES_FAIL; }
    r->mx.rate = p[0] > 0 ? p[0] : 48000; r->mx.samples = p[1] > 0 ? p[1] : 240; r->mixbufs = p[2]; r->voices = p[4]; r->limit = 100;
    r->mx.nv = r->voices > 0 && r->voices <= VOICE_MAX ? r->voices : VOICE_MAX;
    r->mx.v = calloc((size_t)r->mx.nv, sizeof *r->mx.v); r->mx.res = calloc(RES_MAX, sizeof *r->mx.res);
    if (!r->mx.v || !r->mx.res) die("audren: voice state calloc");
    r->mx.resolve = host_mem;
    pthread_mutex_init(&r->mu, NULL);
    r->ev_r = hle_new_event(&r->ev_w);
    atomic_store(&r->open, 1);
    r->ticking = !pthread_create(&r->tick, NULL, ren_tick, r);
    pthread_mutex_unlock(&g_ren_mu);
    if (q->domain) q->child = obj; else q->move = sess;
    char hx[3 * 0x40 + 1] = ""; for (size_t k = 0; k < 0x40 && k < q->nin; k++) snprintf(hx + 3 * k, 4, "%02x ", q->in[k]);
    LOG("audren: OpenAudioRenderer served by the host (the SDK has no renderer of its own): rate %d, %d samples a frame, %d mix buffers, %d voices, mixed on the CPU. Arguments: %s",
        r->mx.rate, r->mx.samples, r->mixbufs, r->voices, hx);
    return RES_OK;
}

// ---------- the update ----------
static Result request_update(ren_t *r, sf_req *q) {
    sf_buf in = q->na ? q->a[0] : q->x[0], out = q->nb ? q->b[0] : q->c[0];
    if (!in.addr || in.size < 0x40 || !out.addr || out.size < 0x40) { LOG("[RED] audren: RequestUpdate without its buffers (in %#llx+%#llx, out %#llx+%#llx; A %d B %d X %d C %d)",
        (unsigned long long)in.addr, (unsigned long long)in.size, (unsigned long long)out.addr, (unsigned long long)out.size, q->na, q->nb, q->nx, q->nc); return RES_FAIL; }
    const uint8_t *ib = (const uint8_t *)(uintptr_t)in.addr; uint8_t *ob = (uint8_t *)(uintptr_t)out.addr;
    uint32_t h[16]; memcpy(h, ib, sizeof h);
    uint32_t beh = h[1], pools = h[2], voices = h[3], vres = h[4], effects = h[5], mixes = h[6], sinks = h[7], perf = h[8], split = h[9];
    size_t o_pool = 0x40 + beh, o_vres = o_pool + pools, o_voice = o_vres + vres, o_mix = o_voice + voices + effects + split, o_sink = o_mix + mixes,
           o_end = o_sink + sinks + perf;
    if (o_end > in.size) { LOG("[RED] audren: RequestUpdate input of %#llx bytes says %#zx", (unsigned long long)in.size, o_end); return RES_FAIL; }
    unsigned np = pools / IN_POOL, nvo = voices / IN_VOICE, ne = effects / IN_EFFECT, ns = sinks / IN_SINK, nres = vres / IN_VRES, nmx = mixes / IN_MIX;
    size_t total = 0x40 + np * 0x10 + nvo * 0x10 + ne * 0x10 + ns * 0x20 + OUT_PERF + OUT_BEHAVIOR;
    if (total > out.size) { LOG("[RED] audren: RequestUpdate output needs %#zx bytes, the client gave %#llx", total, (unsigned long long)out.size); return RES_FAIL; }
    memset(ob, 0, total);
    uint32_t oh[16] = {h[0], OUT_BEHAVIOR, np * 0x10, nvo * 0x10, 0, ne * 0x10, 0, ns * 0x20, OUT_PERF};
    oh[15] = (uint32_t)total; memcpy(ob, oh, sizeof oh);
    uint8_t *o = ob + 0x40;
    pthread_mutex_lock(&r->mu);
    for (unsigned k = 0; k < np; k++, o += 0x10) {
        uint32_t st; memcpy(&st, ib + o_pool + k * IN_POOL + 0x10, 4);
        st = st == 4 ? 5 : st == 2 ? 3 : st;   // attach / detach as asked
        memcpy(o, &st, 4);
    }
    am_channel_resources(&r->mx, ib + o_vres, nres);
    for (unsigned k = 0; k < nvo; k++, o += 0x10)
        if ((int)k < r->mx.nv && am_voice_update(&r->mx, (int)k, ib + o_voice + k * IN_VOICE, o))
            LOG("[RED] audren: voice %u has sample format %u, which is not mixed (2 PCM16 and 6 ADPCM are)", k, r->mx.v[k].fmt);
    am_mixes(&r->mx, ib + o_mix, nmx, 0);
    am_sinks(&r->mx, ib + o_sink, ns);
    pthread_mutex_unlock(&r->mu);
    if (!r->logged++) LOG("audren: first RequestUpdate: revision %.4s, %u memory pools, %u voices, %u channel resources, %u effects, %u mixes, %u sinks (%d inputs: %d %d %d %d %d %d); output %#zx of %#llx bytes; %llu frames since the start",
        (const char *)ib, np, nvo, nres, ne, nmx, ns, r->mx.sink_n, r->mx.sink_in[0], r->mx.sink_in[1], r->mx.sink_in[2], r->mx.sink_in[3], r->mx.sink_in[4], r->mx.sink_in[5], total, (unsigned long long)out.size,
        (unsigned long long)atomic_load(&r->frames));
    return RES_OK;   // effects, sinks, performance and behavior (no errors) stay zero
}

static void put32(sf_req *q, uint32_t v) { memcpy(q->out, &v, 4); q->nout = 4; }
Result dm_audren_serve(sf_req *q) {
    pthread_mutex_lock(&g_ren_mu);
    ren_t *r = ren_find(q->slot, q->obj);
    if (q->cmd == SF_CLOSE) {   // an object, or a whole session with its objects
        for (int i = 0; i < REN_MAX * 2; i++)
            if (g_ren[i].used && g_ren[i].slot == q->slot && (q->obj == 0 || g_ren[i].obj == q->obj)) { ren_t *c = &g_ren[i]; pthread_mutex_unlock(&g_ren_mu); ren_close(c); pthread_mutex_lock(&g_ren_mu); }
        pthread_mutex_unlock(&g_ren_mu); return RES_OK;
    }
    pthread_mutex_unlock(&g_ren_mu);
    if (r && r->kind == 2) return RES_OK;   // the audio device object: every request succeeds with nothing
    if (!r) switch (q->cmd) {   // IAudioRendererManager
        case 0: return open_renderer(q);
        case 1: { uint64_t n = 0x100000; memcpy(q->out, &n, 8); q->nout = 8; return RES_OK; }   // the work buffer: the service uses none of it here
        case 2: {
            pthread_mutex_lock(&g_ren_mu);
            unsigned obj = q->domain ? sf_new_object(q->slot) : 0;
            uint32_t sess = q->domain ? 0 : sf_new_session("audren:d", dm_audren_serve);
            ren_new(q->domain ? q->slot : sf_session_slot(sess), obj, 2);
            pthread_mutex_unlock(&g_ren_mu);
            if (q->domain) q->child = obj; else q->move = sess;
            return RES_OK;
        }
        default: LOG("[RED] audren: manager command %u not served", q->cmd); return RES_OK;
    }
    switch (q->cmd) {   // IAudioRenderer
        case 0: put32(q, (uint32_t)r->mx.rate); return RES_OK;
        case 1: put32(q, (uint32_t)r->mx.samples); return RES_OK;
        case 2: put32(q, (uint32_t)r->mixbufs); return RES_OK;
        case 3: put32(q, atomic_load(&r->started) ? 0 : 1); return RES_OK;
        case 4: return request_update(r, q);
        case 5: atomic_store(&r->started, 1); return RES_OK;
        case 6: atomic_store(&r->started, 0); return RES_OK;
        case 7: q->copy = hle_dup_readable_handle(r->ev_r); return q->copy ? RES_OK : RES_FAIL;
        case 8: if (q->nin >= 4) memcpy(&r->limit, q->in, 4); return RES_OK;
        case 9: put32(q, r->limit); return RES_OK;
        default: LOG("[RED] audren: renderer command %u not served", q->cmd); return RES_OK;
    }
}
