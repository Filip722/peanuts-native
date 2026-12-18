// ARM32 movie::Decoder take-over: the protocol of hle_movie.c (64-bit games), served for a
// 32-bit guest. The SDK's own Decoder opens NVIDIA's hardware decoder (NvMMLiteOpenVideo →
// NvRmChannelOpen → NvOsDrvOpen), and NvOs aborts in InitCheck: the runtime never initialises
// NVIDIA's stack (Pikmin 3 Deluxe's opening movie, after the difficulty choice).
//
// The protocol (hle_movie.c has the history of each rule):
//   - the client registers 4 events {input available, output ready, format changed, error};
//   - input: AcquireInputBufferIndex → GetInputBuffer → SendInputBufferForDecode(index, offset,
//     size, time µs, flags); no input after an end-of-stream packet until Flush / Stop;
//   - output: AcquireOutputBufferIndex → GetOutputBufferFormat / GetOutputBuffer (one NV12
//     frame or PCM16 block into the client's Buffer) → ReleaseOutputBufferIndex.
// Differences from hle_movie.c, for the ARM32 runtime:
//   - Host code runs on host stacks here, so a packet is decoded inside the call that queued it
//     (or the release that freed an output), and events are signalled on that guest thread at
//     once. There is no decoder thread and no deferred-signal thread.
//   - Buffer / MediaData / SignalEvent are the SDK's own functions, called as guest code
//     (A32MovieGuest.call); the host never relies on their layouts.
//   - Input buffers are guest memory (the SDK's malloc); output frames are host memory, copied
//     into the client's buffer by GetOutputBuffer.
//   - The decoder object (vptr, impl) gets a copy of the SDK vtable whose destructors are the
//     bindings, so a virtual delete reaches the host destructor; impl is a token, never a
//     host pointer.
// Not served: Vorbis tracks, the native-texture mode (NVN textures), AV1. Such a decoder keeps
// no host object and every method returns the SDK's failure code, with one log line.
#include "movie.h"
#include "movie_codec.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { NIN = 4, NOUT_MAX = 32, NOUT_VIDEO = 16, NOUT_AAC = 32, DECODERS = 16 };
enum { NO_INPUT = 0x1011, NO_OUTPUT = 0x100e, FAIL = 0x1000, BAD_ARG = 0x100b };
enum { TYPE_AVC = 1, TYPE_VP8 = 2, TYPE_VP9 = 3, TYPE_AAC = 4, TYPE_VORBIS = 5 };
enum { FMT_PCM16 = 1, FMT_ABGR = 3, FMT_NV12 = 4, MODE_TEX = 2 };
#define TOKEN 0x4d440000u        // "MD" | index: the guest's impl word
#define PCM_CAP (2048 * 8 * 2)   // one AAC frame (SBR: 2048 samples) of 8 channels, 16 bits

static uint32_t sym[A32_MS_COUNT];
static struct { uint32_t guest; int method; } served[48];
static unsigned nserved;

void a32_movie_note(uint32_t guest, int method) {
    if (nserved < 48 && guest && method >= 0) { served[nserved].guest = guest & ~1u; served[nserved++].method = method; }
}
static int available;

typedef struct {
    int used, pic, cli;
    int64_t pts;
    uint32_t flags;
    uint8_t *frm;
    size_t cap, bytes;
} OutSlot;

typedef struct {
    int live;
    pthread_mutex_t mu;   // queues and slots
    pthread_mutex_t dmu;  // decoding: packets enter the codec one at a time, in order
    uint32_t self;
    int type, fmt, mode, nout, out_align;
    uint32_t evc, ev[4];
    int w, h, fmt_sent, started, in_eos;
    uint32_t in[NIN], incap;
    int infree[NIN], ninfree, inown[NIN];
    OutSlot out[NOUT_MAX];
    int outq[NOUT_MAX], noutq;
    struct { int in, off, size; int64_t pts; uint32_t flags; } pend[NIN];
    int npend;
    A32MovieCodec *codec;
    int sbr, ch, rate, avc_drain;
    int64_t drain_pts;
    int cs_said;
    unsigned long ncall[A32_MOVIE_METHODS];
    unsigned red;
} Dec;

static Dec decs[DECODERS];
static pthread_mutex_t tab_mu = PTHREAD_MUTEX_INITIALIZER;
static uint32_t own_vtable; // guest copy of the SDK vtable, +8 is the vptr

#define LOG(...) fprintf(stderr, "[a32] movie: " __VA_ARGS__)
// The first 12 calls of a method, then every 2^k-th.
#define TRACE(d, m, ...) do { unsigned long n_ = ++(d)->ncall[m]; \
    if (n_ <= 12 || !(n_ & (n_ - 1))) LOG(__VA_ARGS__); } while (0)

int a32_movie_available(void) { return available; }

int a32_movie_resolve(uint32_t (*lookup)(void *ctx, const char *name, int function), void *ctx) {
    static const struct { int id; const char *name, *old; int function, required; } names[] = {
        {A32_MS_SET_DATA, "_ZN5movie6Buffer18SetDataAndCapacityEPvj", "_ZN5movie6Buffer18SetDataAndCapacityEPvm", 1, 1},
        {A32_MS_SET_RANGE, "_ZN5movie6Buffer8SetRangeEii", "_ZN5movie6Buffer8SetRangeEjj", 1, 1},
        {A32_MS_DATA, "_ZNK5movie6Buffer4DataEv", "_ZN5movie6Buffer4DataEv", 1, 1},
        {A32_MS_CAPACITY, "_ZNK5movie6Buffer8CapacityEv", "_ZN5movie6Buffer8CapacityEv", 1, 1},
        {A32_MS_SIZE, "_ZNK5movie6Buffer4SizeEv", "_ZN5movie6Buffer4SizeEv", 1, 1},
        {A32_MS_SET_I32, "_ZN5movie9MediaData8SetInt32EPKci", "_ZN5movie11NnMediaData8SetInt32EPKci", 1, 1},
        {A32_MS_SET_RECT, "_ZN5movie9MediaData7SetRectEPKciiii", "_ZN5movie11NnMediaData7SetRectEPKciiii", 1, 1},
        {A32_MS_FIND_I32, "_ZNK5movie9MediaData9FindInt32EPKcPi", "_ZNK5movie11NnMediaData9FindInt32EPKcPi", 1, 1},
        {A32_MS_FIND_BUFFER, "_ZNK5movie9MediaData10FindBufferEPKcPPNS_6BufferE", "_ZNK5movie11NnMediaData10FindBufferEPKcPPNS_6BufferE", 1, 1},
        {A32_MS_SIGNAL, "_ZN2nn2os11SignalEventEPNS0_9EventTypeE", NULL, 1, 1},
        {A32_MS_MALLOC, "malloc", "_Znwj", 1, 1},
        {A32_MS_FREE, "free", "_ZdlPv", 1, 1},
        {A32_MS_DELETE, "_ZdlPv", NULL, 1, 0},
        {A32_MS_VTABLE, "_ZTVN5movie7DecoderE", NULL, 0, 0},
        {A32_MS_SDK_DTOR1, "_ZN5movie7DecoderD1Ev", NULL, 1, 0},
        {A32_MS_SDK_DTOR0, "_ZN5movie7DecoderD0Ev", NULL, 1, 0},
        {A32_MS_SDK_DTOR2, "_ZN5movie7DecoderD2Ev", NULL, 1, 0},
    };
    memset(sym, 0, sizeof sym);
    available = 0;
    own_vtable = 0;
    if (!lookup(ctx, "_ZN5movie7Decoder5StartEv", 1)) return 0; // no movie library
    int ok = 1;
    for (size_t i = 0; i < sizeof names / sizeof *names; ++i) {
        uint32_t a = lookup(ctx, names[i].name, names[i].function);
        if (!a && names[i].old) a = lookup(ctx, names[i].old, names[i].function);
        sym[names[i].id] = a;
        if (!a && names[i].required) {
            LOG("the SDK has no %s: the SDK's own decoder stays (no host take-over)\n", names[i].name);
            ok = 0;
        }
    }
    available = ok;
    if (ok) LOG("host decoder ready (H.264 / VP8 / VP9 video as NV12, AAC audio); SDK at 0x%x 0x%x 0x%x 0x%x, vtable 0x%x\n",
                sym[A32_MS_SET_DATA], sym[A32_MS_SET_I32], sym[A32_MS_SIGNAL], sym[A32_MS_MALLOC], sym[A32_MS_VTABLE]);
    return ok;
}

// Parameters of a mangled constructor, after "C1E" / "C2E": enough of the Itanium grammar for
// the SDK's (enums as NS_<n><name>E or <n><name>, builtins, substitutions). -1 when unsure.
static int movie_ctor_params(const char *p) {
    int n = 0;
    while (*p) {
        if (*p == 'S' && (p[1] == '_' || (p[1] >= '0' && p[1] <= '9'))) {
            p = strchr(p, '_');
            if (!p) return -1;
            ++p;
        } else if (!strncmp(p, "NS_", 3)) {
            p += 3;
            while (*p >= '0' && *p <= '9') {
                char *end;
                long len = strtol(p, &end, 10);
                if ((long)strlen(end) < len) return -1;
                p = end + len;
            }
            if (*p++ != 'E') return -1;
        } else if (*p >= '0' && *p <= '9') {
            char *end;
            long len = strtol(p, &end, 10);
            if ((long)strlen(end) < len) return -1;
            p = end + len;
        } else if (strchr("bcahstijlmxyfdv", *p)) {
            ++p;
        } else {
            return -1;
        }
        ++n;
    }
    return n;
}

// A movie::Decoder export → its method, or -1 (logged as not served).
int a32_movie_method(const char *name) {
    static const struct { const char *stem; int method; } stems[] = {
        {"9ConfigureE", A32_MOVIE_CONFIGURE},
        {"20RegisterClientEventsE", A32_MOVIE_REGISTER_EVENTS},
        {"5StartEv", A32_MOVIE_START},
        {"4StopEv", A32_MOVIE_STOP},
        {"5ResetEv", A32_MOVIE_RESET},
        {"5FlushEv", A32_MOVIE_FLUSH},
        {"23AcquireInputBufferIndexE", A32_MOVIE_ACQUIRE_INPUT},
        {"14GetInputBufferE", A32_MOVIE_GET_INPUT},
        {"24SendInputBufferForDecodeEiiixj", A32_MOVIE_SEND_INPUT},
        {"24AcquireOutputBufferIndexE", A32_MOVIE_ACQUIRE_OUTPUT},
        {"15GetOutputFormatE", A32_MOVIE_OUTPUT_FORMAT},
        {"21GetOutputBufferFormatE", A32_MOVIE_OUTPUT_BUFFER_FORMAT},
        {"19GetOutputBufferSizeE", A32_MOVIE_OUTPUT_SIZE},
        {"15GetOutputBufferEiPNS_6BufferEPNS_9MediaDataE", A32_MOVIE_GET_OUTPUT_FORMAT},
        {"15GetOutputBufferEiPNS_6BufferE", A32_MOVIE_GET_OUTPUT},
        {"24ReleaseOutputBufferIndexE", A32_MOVIE_RELEASE_OUTPUT},
        {"12GetLastErrorEv", A32_MOVIE_LAST_ERROR},
        {"D1Ev", A32_MOVIE_DTOR},
        {"D2Ev", A32_MOVIE_DTOR},
        {"D0Ev", A32_MOVIE_DTOR_DELETE},
    };
    const char *rest = !strncmp(name, "_ZN5movie7Decoder", 17) ? name + 17 :
                       !strncmp(name, "_ZNK5movie7Decoder", 18) ? name + 18 : NULL;
    if (!rest) return -1;
    if ((rest[0] == 'C') && (rest[1] == '1' || rest[1] == '2') && rest[2] == 'E') {
        int n = movie_ctor_params(rest + 3);
        return n == 4 ? A32_MOVIE_CTOR5 : n == 3 ? A32_MOVIE_CTOR4 : n == 2 ? A32_MOVIE_CTOR3 : -1;
    }
    for (size_t i = 0; i < sizeof stems / sizeof *stems; ++i)
        if (!strcmp(rest, stems[i].stem) ||
            (stems[i].stem[strlen(stems[i].stem) - 1] == 'E' && !strncmp(rest, stems[i].stem, strlen(stems[i].stem))))
            return stems[i].method; // the first match: GetOutputBuffer's MediaData form is listed first
    return -1;
}

// ---------- Guest access ----------
static int rd32(const A32MovieGuest *g, uint32_t addr, uint32_t *v) {
    const uint8_t *p = addr ? g->map(g->ctx, addr, 4, 0) : NULL;
    if (!p) return 0;
    memcpy(v, p, 4);
    return 1;
}

static int wr(const A32MovieGuest *g, uint32_t addr, const void *v, uint32_t n) {
    uint8_t *p = addr ? g->map(g->ctx, addr, n, 1) : NULL;
    if (!p) return 0;
    g->write_prepare(g->ctx, p, n);
    memcpy(p, v, n);
    return 1;
}

static int wr32(const A32MovieGuest *g, uint32_t addr, uint32_t v) { return wr(g, addr, &v, 4); }

static uint32_t gcall(const A32MovieGuest *g, int s, const uint32_t *a, unsigned n) {
    uint32_t ret = 0;
    if (!sym[s] || !g->call(g->ctx, sym[s], a, n, &ret)) return 0;
    return ret;
}

static uint32_t gstr(const A32MovieGuest *g, const char *s) {
    return g->push(g->ctx, s, (uint32_t)strlen(s) + 1);
}

static int find_i32(const A32MovieGuest *g, uint32_t md, const char *key, int *v) {
    uint32_t zero = 0, k = gstr(g, key), out = g->push(g->ctx, &zero, 4), got = 0;
    if (!md || !k || !out) return 0;
    uint32_t a[3] = {md, k, out};
    if (!(gcall(g, A32_MS_FIND_I32, a, 3) & 0xff) || !rd32(g, out, &got)) return 0;
    *v = (int)got;
    return 1;
}

static void set_i32(const A32MovieGuest *g, uint32_t md, const char *key, int v) {
    uint32_t k = gstr(g, key), a[3] = {md, k, (uint32_t)v};
    if (k) gcall(g, A32_MS_SET_I32, a, 3);
}

static void set_rect(const A32MovieGuest *g, uint32_t md, const char *key, int l, int t, int r, int b) {
    uint32_t k = gstr(g, key), a[6] = {md, k, (uint32_t)l, (uint32_t)t, (uint32_t)r, (uint32_t)b};
    if (k) gcall(g, A32_MS_SET_RECT, a, 6);
}

// A MediaData Buffer's bytes (a host view of guest memory), or NULL.
static const uint8_t *find_bytes(const A32MovieGuest *g, uint32_t md, const char *key, uint32_t *n) {
    uint32_t zero = 0, k = gstr(g, key), out = g->push(g->ctx, &zero, 4), buf = 0;
    if (!md || !k || !out) return NULL;
    uint32_t a[3] = {md, k, out};
    if (!(gcall(g, A32_MS_FIND_BUFFER, a, 3) & 0xff) || !rd32(g, out, &buf) || !buf) return NULL;
    uint32_t data = gcall(g, A32_MS_DATA, &buf, 1), size = gcall(g, A32_MS_SIZE, &buf, 1);
    if (!data || !size || size > (16u << 20)) return NULL;
    *n = size;
    return g->map(g->ctx, data, size, 0);
}

static void set_data(const A32MovieGuest *g, uint32_t buf, uint32_t data, uint32_t cap) {
    uint32_t a[3] = {buf, data, cap};
    gcall(g, A32_MS_SET_DATA, a, 3);
}

static void set_range(const A32MovieGuest *g, uint32_t buf, int off, int size) {
    uint32_t a[3] = {buf, (uint32_t)off, (uint32_t)size};
    gcall(g, A32_MS_SET_RANGE, a, 3);
}

// An EventType the host may signal: word aligned and writable.
static int ev_ok(const A32MovieGuest *g, uint32_t p) {
    return p && !(p & 3) && g->map(g->ctx, p, 8, 1);
}

// The client's entry is read at signal time, as the SDK does; when it is not an event (any
// longer), the one it held at registration is used (hle_movie.c md_event).
static void event(const A32MovieGuest *g, Dec *d, int i) {
    uint32_t p = 0;
    if (d->evc) rd32(g, d->evc + 4 * (uint32_t)i, &p);
    if (!ev_ok(g, p)) p = d->ev[i];
    if (p) gcall(g, A32_MS_SIGNAL, &p, 1);
}

// ---------- Decoders ----------
static Dec *dec_of(const A32MovieGuest *g, uint32_t self) {
    uint32_t token = 0;
    if (!self || !rd32(g, self + 4, &token) || (token & 0xffff0000u) != TOKEN) return NULL;
    uint32_t i = token & 0xffff;
    if (i >= DECODERS) return NULL;
    Dec *d = &decs[i];
    return d->live && d->self == self ? d : NULL;
}

static void dims(const Dec *d, int *w, int *h) {
    *w = d->w > 0 ? d->w : 1920;
    *h = d->h > 0 ? d->h : 1080;
}

static size_t frame_bytes(const Dec *d) {
    int w, h;
    dims(d, &w, &h);
    return (size_t)w * (size_t)h * 3 / 2;
}

static int slot_room(OutSlot *s, size_t need) {
    if (s->cap >= need) return 1;
    uint8_t *p = realloc(s->frm, need);
    if (!p) return 0;
    s->frm = p;
    s->cap = need;
    return 1;
}

// VP9 key frame uncompressed header → size (VP9 spec 6.2), as hle_movie.c vp9_size.
static int vp9_size(const uint8_t *p, int n, int *w, int *h) {
    int bit = 0;
    unsigned v;
#define RB(k) do { v = 0; for (int i_ = 0; i_ < (k); i_++, bit++) { if (bit >> 3 >= n) return 0; \
        v = v << 1 | (unsigned)(p[bit >> 3] >> (7 - (bit & 7)) & 1); } } while (0)
    RB(2); if (v != 2) return 0;
    RB(1); unsigned lo = v; RB(1); unsigned prof = v << 1 | lo;
    if (prof == 3) RB(1);
    RB(1); if (v) return 0;
    RB(1); if (v) return 0;
    RB(2);
    RB(24); if (v != 0x498342) return 0;
    if (prof >= 2) RB(1);
    RB(3);
    if (v != 7) { RB(1); if (prof == 1 || prof == 3) RB(3); }
    else if (prof == 1 || prof == 3) RB(1);
    RB(16); *w = (int)v + 1;
    RB(16); *h = (int)v + 1;
#undef RB
    return 1;
}

static int vp8_size(const uint8_t *p, int n, int *w, int *h) {
    if (n < 10 || (p[0] & 1) || memcmp(p + 3, "\x9d\x01\x2a", 3)) return 0;
    int x = (p[6] | p[7] << 8) & 0x3fff, y = (p[8] | p[9] << 8) & 0x3fff;
    if (!x || !y) return 0;
    *w = x;
    *h = y;
    return 1;
}

static int audio(const Dec *d) { return d->type == TYPE_AAC; }

static void enqueue(Dec *d, int s) {
    if (d->noutq < NOUT_MAX) d->outq[d->noutq++] = s;
}

static int free_slot(const Dec *d) {
    for (int k = 0; k < d->nout; ++k)
        if (!d->out[k].used) return k;
    return -1;
}

// Decode what is queued while an output slot is free (hle_movie.c md_pump, synchronous):
// sets *in / *out when the input / output events are due.
static void pump(const A32MovieGuest *g, Dec *d, int *sig_in, int *sig_out) {
    pthread_mutex_lock(&d->dmu);
    for (;;) {
        pthread_mutex_lock(&d->mu);
        int w, h;
        dims(d, &w, &h);
        if (d->avc_drain) { // H.264 end of stream: queued pictures one per free slot, then the flag
            int s = free_slot(d);
            if (s < 0) { pthread_mutex_unlock(&d->mu); break; }
            d->out[s].used = 1;
            int room = slot_room(&d->out[s], frame_bytes(d));
            pthread_mutex_unlock(&d->mu);
            int64_t pts = 0;
            int got = room && a32mc_video(d->codec, NULL, 0, 0, 1, 1, d->out[s].frm, w, h, &pts);
            pthread_mutex_lock(&d->mu);
            d->out[s].pic = got;
            d->out[s].pts = got ? pts : d->drain_pts;
            d->out[s].flags = got ? 0 : 4;
            enqueue(d, s);
            if (!got) d->avc_drain = 0;
            pthread_mutex_unlock(&d->mu);
            *sig_out = 1;
            continue;
        }
        // H.264 pictures ready with no packet waiting: MediaCodec gives some late.
        if (!d->npend && d->type == TYPE_AVC && d->started && !d->in_eos && d->fmt_sent) {
            int s = free_slot(d);
            if (s < 0) { pthread_mutex_unlock(&d->mu); break; }
            d->out[s].used = 1;
            int room = slot_room(&d->out[s], frame_bytes(d));
            pthread_mutex_unlock(&d->mu);
            int64_t pts = 0;
            int got = room && a32mc_video(d->codec, NULL, 0, 0, 0, 1, d->out[s].frm, w, h, &pts);
            pthread_mutex_lock(&d->mu);
            if (got) {
                d->out[s].pic = 1;
                d->out[s].pts = pts;
                d->out[s].flags = 0;
                enqueue(d, s);
            } else {
                d->out[s].used = 0;
            }
            pthread_mutex_unlock(&d->mu);
            if (!got) break;
            *sig_out = 1;
            continue;
        }
        int slot = d->npend ? free_slot(d) : -1;
        if (slot < 0) { pthread_mutex_unlock(&d->mu); break; }
        __typeof__(d->pend[0]) pk = d->pend[0];
        memmove(d->pend, d->pend + 1, (size_t)--d->npend * sizeof *d->pend);
        d->out[slot].used = 1;
        int avc = d->type == TYPE_AVC, eos = (pk.flags & 4) != 0;
        if (eos && (pk.pts < 0 || (uint32_t)pk.size >= d->incap)) pk.size = 0;
        int room = slot_room(&d->out[slot], audio(d) ? PCM_CAP : frame_bytes(d));
        uint32_t src = d->in[pk.in] + (uint32_t)pk.off;
        pthread_mutex_unlock(&d->mu);
        int got = 0;
        int64_t pts_out = pk.pts;
        const uint8_t *p = pk.size > 0 ? g->map(g->ctx, src, (uint32_t)pk.size, 0) : NULL;
        if (pk.size > 0 && !p && !d->red++) LOG("packet at 0x%x+0x%x is not readable: dropped\n", src, pk.size);
        if (room && audio(d) && p) {
            int max = 1024 * (d->sbr ? 2 : 1) * (d->ch > 0 ? d->ch : 2);
            if (max * 2 > PCM_CAP) max = PCM_CAP / 2;
            int vals = a32mc_audio(d->codec, p, pk.size, pk.pts, (int16_t *)d->out[slot].frm, max, &d->rate, &d->ch);
            d->out[slot].bytes = vals > 0 ? (size_t)vals * 2 : 0;
            got = vals > 0;
        } else if (room && !audio(d) && (p || (avc && eos))) {
            got = a32mc_video(d->codec, p, p ? pk.size : 0, pk.pts, avc && eos, 0, d->out[slot].frm, w, h, &pts_out);
            if (!avc) pts_out = pk.pts;
        }
        int more = avc && eos && got;
        pthread_mutex_lock(&d->mu);
        d->infree[d->ninfree++] = pk.in;
        int ready = got || eos;
        if (ready) {
            d->out[slot].pic = got;
            d->out[slot].pts = got ? pts_out : pk.pts;
            d->out[slot].flags = more ? pk.flags & ~4u : pk.flags;
            enqueue(d, slot);
        } else {
            d->out[slot].used = 0;
        }
        if (more) { d->avc_drain = 1; d->drain_pts = pk.pts; }
        int ineos = d->in_eos;
        pthread_mutex_unlock(&d->mu);
        if (!ineos) *sig_in = 1;
        if (ready) *sig_out = 1;
    }
    pthread_mutex_unlock(&d->dmu);
}

static void pump_signal(const A32MovieGuest *g, Dec *d) {
    int in = 0, out = 0;
    pump(g, d, &in, &out);
    if (in) event(g, d, 0);
    if (out) event(g, d, 1);
}

// Clear queues and slots; close: a new codec (Stop, Reset), else the queued pictures are
// dropped (Flush). A flush keeps each slot's last picture (hle_movie.c md_reset).
static void reset(Dec *d, int close) {
    pthread_mutex_lock(&d->dmu);
    if (close) {
        a32mc_free(d->codec);
        d->codec = a32mc_open(d->type);
    } else {
        a32mc_drop(d->codec);
    }
    pthread_mutex_lock(&d->mu);
    for (int i = 0; i < NIN; ++i) { d->infree[i] = i; d->inown[i] = 0; }
    d->ninfree = NIN;
    d->noutq = d->npend = d->avc_drain = d->in_eos = 0;
    for (int i = 0; i < NOUT_MAX; ++i) {
        d->out[i].used = d->out[i].cli = 0;
        if (close) d->out[i].pic = 0;
    }
    pthread_mutex_unlock(&d->mu);
    pthread_mutex_unlock(&d->dmu);
}

// The decoder's own vtable: the SDK's, with its destructors pointing at the bindings.
static uint32_t vptr(const A32MovieGuest *g) {
    if (own_vtable) return own_vtable + 8;
    if (!sym[A32_MS_VTABLE]) return 0; // no exported vtable: the object's vptr is left as it is
    uint32_t sdk = sym[A32_MS_VTABLE], words[40] = {0};
    unsigned n = 0;
    while (n < 40 && rd32(g, sdk + 4 * n, &words[n])) ++n;
    if (n < 4) return sdk + 8;
    uint32_t d1 = g->method_address(g->ctx, A32_MOVIE_DTOR), d0 = g->method_address(g->ctx, A32_MOVIE_DTOR_DELETE);
    unsigned swapped = 0;
    for (unsigned i = 2; i < n; ++i) {
        uint32_t w = words[i] & ~1u;
        if (w && (w == (sym[A32_MS_SDK_DTOR1] & ~1u) || w == (sym[A32_MS_SDK_DTOR2] & ~1u)) && d1) { words[i] = d1; ++swapped; }
        else if (w && w == (sym[A32_MS_SDK_DTOR0] & ~1u) && d0) { words[i] = d0; ++swapped; }
        else for (unsigned k = 0; w && k < nserved; ++k) // a virtual method of the SDK's: the game calls it through the vtable
            if (served[k].guest == w) { uint32_t s = g->method_address(g->ctx, (unsigned)served[k].method); if (s) { words[i] = s; ++swapped; } break; }
    }
    uint32_t bytes = 4 * n, copy = gcall(g, A32_MS_MALLOC, &bytes, 1);
    if (!copy || !wr(g, copy, words, bytes)) {
        LOG("no guest memory for the decoder's vtable: the SDK's is used (a virtual delete reaches the SDK)\n");
        return sdk + 8;
    }
    own_vtable = copy;
    LOG("decoder vtable 0x%x: %u of %u entries point at the host\n", copy, swapped, n);
    return own_vtable + 8;
}

static void construct(const A32MovieGuest *g, uint32_t self, int type, int fmt, int mode, int prio, int align) {
    uint32_t vp = vptr(g);
    if (!wr32(g, self + 4, 0) || (vp && !wr32(g, self, vp))) { LOG("decoder object 0x%x is not writable\n", self); return; }
    int is_audio = type == TYPE_AAC && fmt == FMT_PCM16;
    int is_video = type >= TYPE_AVC && type <= TYPE_VP9 && fmt == FMT_NV12 && mode != MODE_TEX;
    if (!is_audio && !is_video) {
        LOG("decoder type %d output %d mode %d is not served on the host (%s): every method returns failure\n",
            type, fmt, mode, type == TYPE_VORBIS ? "Vorbis" : mode == MODE_TEX ? "native texture mode" : "type or format");
        return;
    }
    pthread_mutex_lock(&tab_mu);
    int idx = -1;
    for (int i = 0; i < DECODERS && idx < 0; ++i)
        if (!decs[i].live) idx = i;
    if (idx < 0) { pthread_mutex_unlock(&tab_mu); LOG("more than %d decoders\n", DECODERS); return; }
    Dec *d = &decs[idx];
    for (int k = 0; k < NOUT_MAX; ++k) free(d->out[k].frm);
    memset(d, 0, sizeof *d);
    pthread_mutex_init(&d->mu, NULL);
    pthread_mutex_init(&d->dmu, NULL);
    d->live = 1;
    pthread_mutex_unlock(&tab_mu);
    d->self = self;
    d->type = type;
    d->fmt = fmt;
    d->mode = mode;
    d->out_align = align;
    d->nout = is_audio ? NOUT_AAC : NOUT_VIDEO;
    d->codec = a32mc_open(type);
    // Input buffers in guest memory (the SDK's malloc): 2 MB each, or less if the heap is short.
    static const uint32_t caps[] = {2u << 20, 1u << 20, 512u << 10};
    for (unsigned c = 0; c < 3 && !d->incap; ++c) {
        uint32_t got[NIN] = {0};
        unsigned n = 0;
        for (; n < NIN; ++n) {
            uint32_t bytes = caps[c];
            if (!(got[n] = gcall(g, A32_MS_MALLOC, &bytes, 1))) break;
        }
        if (n == NIN) {
            memcpy(d->in, got, sizeof got);
            d->incap = caps[c];
        } else {
            for (unsigned k = 0; k < n; ++k) gcall(g, A32_MS_FREE, &got[k], 1);
        }
    }
    for (int i = 0; i < NIN; ++i) d->infree[i] = i;
    d->ninfree = NIN;
    if (!d->codec || !d->incap) {
        LOG("decoder type %d: %s; every method returns failure\n", type, d->codec ? "no guest memory for its inputs" : "no host codec");
        a32mc_free(d->codec);
        d->live = 0;
        return;
    }
    wr32(g, self + 4, TOKEN | (uint32_t)idx);
    LOG("decoder 0x%x: type %d output %d mode %d priority %d, %u inputs of %u KB\n",
        self, type, fmt, mode, prio, NIN, d->incap >> 10);
}

static void destroy(const A32MovieGuest *g, uint32_t self) {
    Dec *d = dec_of(g, self);
    if (!d) return;
    LOG("decoder 0x%x destroyed: %lu packets in, %lu outputs\n", self,
        d->ncall[A32_MOVIE_SEND_INPUT], d->ncall[A32_MOVIE_ACQUIRE_OUTPUT]);
    pthread_mutex_lock(&d->dmu);
    a32mc_free(d->codec);
    d->codec = NULL;
    pthread_mutex_unlock(&d->dmu);
    for (int i = 0; i < NIN; ++i)
        if (d->in[i]) gcall(g, A32_MS_FREE, &d->in[i], 1);
    for (int k = 0; k < NOUT_MAX; ++k) { free(d->out[k].frm); d->out[k].frm = NULL; d->out[k].cap = 0; }
    wr32(g, self + 4, 0);
    pthread_mutex_destroy(&d->mu);
    pthread_mutex_destroy(&d->dmu);
    pthread_mutex_lock(&tab_mu);
    d->live = 0;
    pthread_mutex_unlock(&tab_mu);
}

static int configure(const A32MovieGuest *g, Dec *d, uint32_t md) {
    static const char *const keys[] = {"csd-0", "csd-1", "avcc"};
    uint32_t n = 0;
    for (unsigned k = 0; k < 3 && md; ++k) {
        if (audio(d) && k) break;
        if (!audio(d) && d->type != TYPE_AVC) break;
        const uint8_t *p = find_bytes(g, md, keys[k], &n);
        if (!p) continue;
        pthread_mutex_lock(&d->dmu);
        a32mc_config(d->codec, keys[k], p, n);
        pthread_mutex_unlock(&d->dmu);
        if (audio(d) && !k) d->sbr = (p[0] >> 3) == 5 || (p[0] >> 3) == 29;
    }
    int w = 0, h = 0, ch = 0, rate = 0;
    if (audio(d)) {
        if (md) { find_i32(g, md, "channel-count", &ch); find_i32(g, md, "sample-rate", &rate); }
        if (ch > 0) d->ch = ch;
        if (rate > 0) d->rate = rate;
        // A track of 24 kHz or less: the decoder finds SBR in the frames and gives twice the rate, 2,048 samples a
        // channel a frame. Pikmin 3 Deluxe's opening movie (24,000 Hz in the container) played choppy at 1,024
        if (d->rate > 0 && d->rate <= 24000) d->sbr = 1;
        TRACE(d, A32_MOVIE_CONFIGURE, "Configure (AAC): %d channels %d Hz%s\n", ch, rate, d->sbr ? ", SBR" : "");
        return 0;
    }
    if (md) { find_i32(g, md, "width", &w); find_i32(g, md, "height", &h); }
    pthread_mutex_lock(&d->mu);
    if (w > 0 && h > 0 && !d->fmt_sent) { d->w = w; d->h = h; }
    pthread_mutex_unlock(&d->mu);
    TRACE(d, A32_MOVIE_CONFIGURE, "Configure (%s): %d x %d\n",
          d->type == TYPE_AVC ? "H.264" : d->type == TYPE_VP8 ? "VP8" : "VP9", w, h);
    return 0;
}

static int colorspace(Dec *d) {
    int b709 = 0, full = 0;
    int cs = d->codec && a32mc_colour(d->codec, &b709, &full) ? (b709 == 2 ? 5 : (b709 ? 3 : 1) + (full != 0)) : 1;
    if (cs != d->cs_said) { d->cs_said = cs; LOG("nv12-colorspace %d\n", cs); }
    return cs;
}

static void format(const A32MovieGuest *g, Dec *d, uint32_t md) {
    if (audio(d)) {
        set_i32(g, md, "channel-count", d->ch > 0 ? d->ch : 2);
        set_i32(g, md, "sample-rate", d->rate > 0 ? d->rate : 48000);
        return;
    }
    int w, h;
    dims(d, &w, &h);
    set_i32(g, md, "width", w);
    set_i32(g, md, "height", h);
    set_rect(g, md, "crop", 0, 0, w - 1, h - 1);
    set_i32(g, md, "stride", w);
    set_i32(g, md, "slice-height", h);
    set_i32(g, md, "nv12-y-stride", w);
    set_i32(g, md, "nv12-y-offset", 0);
    set_i32(g, md, "nv12-uv-offset", w * h);
    set_i32(g, md, "nv12-uv-stride", w);
    set_i32(g, md, "nv12-width", w);
    set_i32(g, md, "nv12-height", h);
    set_i32(g, md, "nv12-colorspace", colorspace(d));
}

static int acquire_input(const A32MovieGuest *g, Dec *d, uint32_t idx, uint32_t left) {
    if (!idx || !left) return BAD_ARG;
    pthread_mutex_lock(&d->mu);
    int r = NO_INPUT, i = -1, n = 0;
    if (d->ninfree && d->started && !d->in_eos) {
        i = d->infree[0];
        memmove(d->infree, d->infree + 1, (size_t)--d->ninfree * sizeof *d->infree);
        d->inown[i] = 1;
        n = d->ninfree;
        r = 0;
    }
    pthread_mutex_unlock(&d->mu);
    wr32(g, idx, (uint32_t)i);
    wr32(g, left, (uint32_t)n);
    TRACE(d, A32_MOVIE_ACQUIRE_INPUT, "AcquireInputBufferIndex -> 0x%x index %d left %d\n", r, i, n);
    return r;
}

static int send_input(const A32MovieGuest *g, Dec *d, int i, int off, int size, int64_t pts, uint32_t flags) {
    if (i < 0 || i >= NIN || off < 0 || size < 0 || (uint32_t)off + (uint32_t)size > d->incap) return BAD_ARG;
    pthread_mutex_lock(&d->mu);
    for (int k = 0; k < d->npend; ++k)
        if (d->pend[k].in == i) { pthread_mutex_unlock(&d->mu); return BAD_ARG; }
    if (d->in_eos) { // after end of stream: the buffer comes back without a decode or a signal
        int owned = d->inown[i];
        if (owned) { d->infree[d->ninfree++] = i; d->inown[i] = 0; }
        pthread_mutex_unlock(&d->mu);
        return owned ? 0 : BAD_ARG;
    }
    if (d->npend == NIN) { pthread_mutex_unlock(&d->mu); return BAD_ARG; }
    for (int k = 0; k < d->ninfree; ++k) // sent after a flush returned it: claimed back
        if (d->infree[k] == i) { memmove(d->infree + k, d->infree + k + 1, (size_t)(--d->ninfree - k) * sizeof *d->infree); break; }
    d->inown[i] = 0;
    if (!d->w && size > 0 && (d->type == TYPE_VP9 || d->type == TYPE_VP8)) {
        const uint8_t *p = g->map(g->ctx, d->in[i] + (uint32_t)off, (uint32_t)size, 0);
        if (p && (d->type == TYPE_VP9 ? vp9_size(p, size, &d->w, &d->h) : vp8_size(p, size, &d->w, &d->h)))
            LOG("key frame: %d x %d\n", d->w, d->h);
    }
    int fmt_now = 0;
    if (!d->fmt_sent) {
        d->fmt_sent = fmt_now = 1;
        if (!d->w && !audio(d)) { d->w = 1920; d->h = 1080; }
    }
    d->pend[d->npend].in = i;
    d->pend[d->npend].off = off;
    d->pend[d->npend].size = size;
    d->pend[d->npend].pts = pts;
    d->pend[d->npend].flags = flags;
    ++d->npend;
    if (flags & 4) d->in_eos = 1;
    pthread_mutex_unlock(&d->mu);
    TRACE(d, A32_MOVIE_SEND_INPUT, "SendInputBufferForDecode index %d offset %d length %d time %lld flags 0x%x\n",
          i, off, size, (long long)pts, flags);
    if (fmt_now) event(g, d, 2);
    pump_signal(g, d);
    return 0;
}

static int acquire_output(const A32MovieGuest *g, Dec *d, uint32_t idx, uint32_t pts, uint32_t flags, uint32_t left) {
    if (!idx || !pts || !flags || !left) return BAD_ARG;
    pthread_mutex_lock(&d->mu);
    int poll = !d->noutq && d->type == TYPE_AVC && d->started && !d->in_eos && d->fmt_sent;
    pthread_mutex_unlock(&d->mu);
    if (poll) pump_signal(g, d); // a picture MediaCodec finished since: hand it out now
    pthread_mutex_lock(&d->mu);
    int r = NO_OUTPUT, s = -1, n = 0;
    int64_t t = 0;
    uint32_t f = 0;
    if (d->noutq && d->started) {
        s = d->outq[0];
        memmove(d->outq, d->outq + 1, (size_t)--d->noutq * sizeof *d->outq);
        t = d->out[s].pts;
        f = d->out[s].flags;
        n = d->noutq;
        d->out[s].cli = 1;
        r = 0;
    }
    pthread_mutex_unlock(&d->mu);
    wr32(g, idx, (uint32_t)s);
    wr32(g, left, (uint32_t)n);
    if (!r) {
        wr(g, pts, &t, 8);
        wr32(g, flags, f);
        TRACE(d, A32_MOVIE_ACQUIRE_OUTPUT, "AcquireOutputBufferIndex -> index %d time %lld flags 0x%x left %d\n", s, (long long)t, f, n);
    }
    return r;
}

static int output_size(const A32MovieGuest *g, Dec *d, uint32_t size, uint32_t mode) {
    if (!size || !mode) return BAD_ARG;
    int n;
    if (audio(d)) {
        n = 1024 * (d->sbr ? 2 : 1) * (d->ch > 0 ? d->ch : 2) * 2;
    } else {
        n = (int)frame_bytes(d);
    }
    wr32(g, size, (uint32_t)n);
    wr32(g, mode, (uint32_t)(d->out_align ? d->out_align : d->mode));
    TRACE(d, A32_MOVIE_OUTPUT_SIZE, "GetOutputBufferSize -> %d\n", n);
    return 0;
}

static int get_output(const A32MovieGuest *g, Dec *d, int i, uint32_t buf) {
    if (!buf || i < 0 || i >= d->nout) return BAD_ARG;
    set_range(g, buf, 0, 0);
    uint32_t data = gcall(g, A32_MS_DATA, &buf, 1), cap = gcall(g, A32_MS_CAPACITY, &buf, 1);
    pthread_mutex_lock(&d->mu);
    OutSlot *s = &d->out[i];
    size_t need = audio(d) ? (s->pic ? s->bytes : 0) : frame_bytes(d);
    // The SDK's CPU mode writes a whole frame whatever capacity the Buffer states, if the memory is
    // there (hle_movie.c h_movie_GetOut); unmapped memory is refused.
    uint8_t *p = data && need ? g->map(g->ctx, data, (uint32_t)need, 1) : NULL;
    if (need && (!p || (audio(d) && cap < need))) {
        pthread_mutex_unlock(&d->mu);
        if (!d->red++) LOG("client output buffer 0x%x (%u bytes) cannot take %zu bytes\n", data, cap, need);
        return BAD_ARG;
    }
    if (need) {
        g->write_prepare(g->ctx, p, need);
        if (s->pic && s->frm) {
            memcpy(p, s->frm, need);
        } else {
            int w, h;
            dims(d, &w, &h);
            memset(p, 16, (size_t)w * (size_t)h);
            memset(p + (size_t)w * (size_t)h, 128, need - (size_t)w * (size_t)h);
        }
    }
    pthread_mutex_unlock(&d->mu);
    set_range(g, buf, 0, (int)need);
    TRACE(d, A32_MOVIE_GET_OUTPUT, "GetOutputBuffer index %d -> %zu bytes%s\n", i, need, s->pic ? "" : " (no picture)");
    return 0;
}

static int release_output(const A32MovieGuest *g, Dec *d, int i) {
    if (i < 0 || i >= d->nout) return BAD_ARG;
    pthread_mutex_lock(&d->mu);
    int held = d->out[i].cli;
    if (held) d->out[i].used = d->out[i].pic = d->out[i].cli = 0;
    int work = held && (d->npend || d->avc_drain || d->type == TYPE_AVC);
    pthread_mutex_unlock(&d->mu);
    TRACE(d, A32_MOVIE_RELEASE_OUTPUT, "release output index %d%s\n", i, held ? "" : ": not held");
    if (work) pump_signal(g, d);
    return 0;
}

void a32_movie_call(const A32MovieGuest *g, unsigned method, uint32_t *r, uint32_t sp) {
    uint32_t self = r[0], st[4] = {0};
    for (unsigned k = 0; k < 4; ++k) rd32(g, sp + 4 * k, &st[k]);
    switch (method) {
    case A32_MOVIE_CTOR5: construct(g, self, (int)r[1], (int)r[2], (int)r[3], (int)st[0], 0); return; // returns this
    case A32_MOVIE_CTOR4: construct(g, self, (int)r[1], (int)r[2], (int)r[3], 0, 0); return;
    case A32_MOVIE_CTOR3: // SDK 3: no mode, formats numbered one lower (hle_movie.c h_movie_Decoder3)
        construct(g, self, (int)r[1], r[2] == 3 ? FMT_NV12 : r[2] == 2 ? FMT_ABGR : (int)r[2], 1, 0, 0x20);
        return;
    case A32_MOVIE_DTOR: destroy(g, self); return;
    case A32_MOVIE_DTOR_DELETE:
        destroy(g, self);
        if (sym[A32_MS_DELETE]) gcall(g, A32_MS_DELETE, &self, 1);
        else gcall(g, A32_MS_FREE, &self, 1);
        return;
    default: break;
    }
    Dec *d = dec_of(g, self);
    if (!d) {
        r[0] = method == A32_MOVIE_START ? 0x2002 : method == A32_MOVIE_STOP ? 0x2003 :
               method == A32_MOVIE_LAST_ERROR ? 0 : FAIL;
        return;
    }
    switch (method) {
    case A32_MOVIE_CONFIGURE: r[0] = (uint32_t)configure(g, d, r[1]); return;
    case A32_MOVIE_REGISTER_EVENTS: {
        for (int i = 0; i < 4; ++i) {
            uint32_t p = 0;
            d->ev[i] = r[1] && rd32(g, r[1] + 4 * (uint32_t)i, &p) && ev_ok(g, p) ? p : 0;
        }
        d->evc = r[1];
        TRACE(d, A32_MOVIE_REGISTER_EVENTS, "RegisterClientEvents 0x%x: 0x%x 0x%x 0x%x 0x%x\n",
              r[1], d->ev[0], d->ev[1], d->ev[2], d->ev[3]);
        r[0] = 0;
        return;
    }
    case A32_MOVIE_START:
        pthread_mutex_lock(&d->mu);
        d->started = 1;
        pthread_mutex_unlock(&d->mu);
        TRACE(d, A32_MOVIE_START, "Start\n");
        event(g, d, 0); // input available (the SDK signals it from its codec thread)
        r[0] = 0;
        return;
    case A32_MOVIE_STOP:
        pthread_mutex_lock(&d->mu);
        d->started = 0;
        pthread_mutex_unlock(&d->mu);
        TRACE(d, A32_MOVIE_STOP, "Stop\n");
        reset(d, 1);
        r[0] = 0;
        return;
    case A32_MOVIE_RESET: TRACE(d, A32_MOVIE_RESET, "Reset\n"); reset(d, 1); d->fmt_sent = 0; r[0] = 0; return;
    case A32_MOVIE_FLUSH: TRACE(d, A32_MOVIE_FLUSH, "Flush\n"); reset(d, 0); r[0] = 0; return;
    case A32_MOVIE_ACQUIRE_INPUT: r[0] = (uint32_t)acquire_input(g, d, r[1], r[2]); return;
    case A32_MOVIE_GET_INPUT:
        if (!r[2] || (int)r[1] < 0 || r[1] >= NIN) { r[0] = BAD_ARG; return; }
        set_data(g, r[2], d->in[r[1]], d->incap);
        set_range(g, r[2], 0, (int)d->incap);
        r[0] = 0;
        return;
    case A32_MOVIE_SEND_INPUT: { // (this, index, offset, size, int64 time [sp], flags [sp + 8])
        int64_t pts = (int64_t)((uint64_t)st[0] | (uint64_t)st[1] << 32);
        r[0] = (uint32_t)send_input(g, d, (int)r[1], (int)r[2], (int)r[3], pts, st[2]);
        return;
    }
    case A32_MOVIE_ACQUIRE_OUTPUT: r[0] = (uint32_t)acquire_output(g, d, r[1], r[2], r[3], st[0]); return;
    case A32_MOVIE_OUTPUT_FORMAT:
        if (!r[1]) { r[0] = BAD_ARG; return; }
        format(g, d, r[1]);
        r[0] = 0;
        return;
    case A32_MOVIE_OUTPUT_BUFFER_FORMAT:
        if (!r[2]) { r[0] = BAD_ARG; return; }
        format(g, d, r[2]);
        r[0] = 0;
        return;
    case A32_MOVIE_OUTPUT_SIZE: r[0] = (uint32_t)output_size(g, d, r[1], r[2]); return;
    case A32_MOVIE_GET_OUTPUT_FORMAT:
        if (r[3]) format(g, d, r[3]);
        r[0] = (uint32_t)get_output(g, d, (int)r[1], r[2]);
        return;
    case A32_MOVIE_GET_OUTPUT: r[0] = (uint32_t)get_output(g, d, (int)r[1], r[2]); return;
    case A32_MOVIE_RELEASE_OUTPUT: r[0] = (uint32_t)release_output(g, d, (int)r[1]); return;
    case A32_MOVIE_LAST_ERROR: r[0] = 0; return;
    default: r[0] = FAIL; return;
    }
}
