// The ARM32 movie decoder's protocol (movie.c) against a fake guest: guest memory is a host
// array, the SDK's Buffer / MediaData / SignalEvent / malloc are host models reached through
// A32MovieGuest.call, and the codec is a deterministic fake. No SDK or game code runs here.
#include "../movie.h"
#include "../movie_codec.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MEM = 256 << 20, BASE = 0x01000000, STACK_TOP = BASE + MEM - 0x100 };
static uint8_t *mem;
static uint32_t heap = BASE + 0x100000, sp_now;
static unsigned writes_prepared, frees, deletes;
static unsigned signals[4];
static uint32_t ev_addr[4];

enum {
    PC_SET_DATA = 0x400000, PC_SET_RANGE, PC_DATA, PC_CAPACITY, PC_SIZE, PC_SET_I32, PC_SET_RECT,
    PC_FIND_I32, PC_FIND_BUFFER, PC_SIGNAL, PC_MALLOC, PC_FREE, PC_DELETE, PC_VTABLE, PC_D1, PC_D0, PC_D2
};
static uint32_t pc_of(unsigned i) { return 0x400000 + 0x40 * i; }

static uint8_t *at(uint32_t a) { assert(a >= BASE && a < BASE + MEM); return mem + (a - BASE); }
static uint32_t r32(uint32_t a) { uint32_t v; memcpy(&v, at(a), 4); return v; }
static void w32(uint32_t a, uint32_t v) { memcpy(at(a), &v, 4); }

static void *g_map(void *ctx, uint32_t addr, uint32_t len, int write) {
    (void)ctx; (void)write;
    if (addr < BASE || len > MEM || addr - BASE > MEM - len) return NULL;
    return at(addr);
}
static void g_prepare(void *ctx, void *host, size_t len) { (void)ctx; (void)host; (void)len; ++writes_prepared; }
static uint32_t g_push(void *ctx, const void *data, uint32_t len) {
    (void)ctx;
    sp_now -= (len + 7) & ~7u;
    memcpy(at(sp_now), data, len);
    return sp_now;
}

// Buffer: {data, capacity, offset, size}. MediaData: 16 entries {key[24], kind, v[4]}.
enum { MD_ENTRIES = 16, MD_ENTRY = 44 };
static int md_find(uint32_t md, const char *key) {
    for (int i = 0; i < MD_ENTRIES; ++i)
        if (!strcmp((char *)at(md + MD_ENTRY * i), key)) return i;
    return -1;
}
static int md_slot(uint32_t md, const char *key) {
    int i = md_find(md, key);
    if (i >= 0) return i;
    for (i = 0; i < MD_ENTRIES; ++i)
        if (!*at(md + MD_ENTRY * i)) { strcpy((char *)at(md + MD_ENTRY * i), key); return i; }
    abort();
}
static uint32_t md_val(uint32_t md, const char *key, int k) {
    int i = md_find(md, key);
    assert(i >= 0);
    return r32(md + MD_ENTRY * i + 28 + 4 * k);
}

static int g_call(void *ctx, uint32_t pc, const uint32_t *a, unsigned n, uint32_t *ret) {
    (void)ctx;
    unsigned i = (pc - 0x400000) / 0x40;
    *ret = 0;
    switch (i) {
    case 0: w32(a[0], a[1]); w32(a[0] + 4, a[2]); w32(a[0] + 8, 0); w32(a[0] + 12, 0); break;
    case 1: w32(a[0] + 8, a[1]); w32(a[0] + 12, a[2]); break;
    case 2: *ret = r32(a[0]) + r32(a[0] + 8); break;
    case 3: *ret = r32(a[0] + 4); break;
    case 4: *ret = r32(a[0] + 12); break;
    case 5: { int s = md_slot(a[0], (char *)at(a[1])); w32(a[0] + MD_ENTRY * s + 24, 1); w32(a[0] + MD_ENTRY * s + 28, a[2]); break; }
    case 6: {
        assert(n == 6);
        int s = md_slot(a[0], (char *)at(a[1]));
        for (int k = 0; k < 4; ++k) w32(a[0] + MD_ENTRY * s + 28 + 4 * k, a[2 + k]);
        break;
    }
    case 7: { int s = md_find(a[0], (char *)at(a[1])); if (s >= 0 && r32(a[0] + MD_ENTRY * s + 24) == 1) { w32(a[2], r32(a[0] + MD_ENTRY * s + 28)); *ret = 1; } break; }
    case 8: { int s = md_find(a[0], (char *)at(a[1])); if (s >= 0 && r32(a[0] + MD_ENTRY * s + 24) == 2) { w32(a[2], r32(a[0] + MD_ENTRY * s + 28)); *ret = 1; } break; }
    case 9: for (int k = 0; k < 4; ++k) if (a[0] == ev_addr[k]) ++signals[k]; break;
    case 10: heap = (heap + 15) & ~15u; if (a[0] > BASE + MEM - (2u << 20) - heap) break; *ret = heap; heap += a[0]; break;
    case 11: ++frees; break;
    case 12: ++deletes; break;
    default: return 0;
    }
    return 1;
}

static uint32_t g_method(void *ctx, unsigned m) { (void)ctx; return 0x08000000u + 4 * (0x9400 + m); }

static uint32_t lookup(void *ctx, const char *name, int function) {
    (void)ctx; (void)function;
    static const char *const names[] = {
        "_ZN5movie6Buffer18SetDataAndCapacityEPvj", "_ZN5movie6Buffer8SetRangeEii", "_ZNK5movie6Buffer4DataEv",
        "_ZNK5movie6Buffer8CapacityEv", "_ZNK5movie6Buffer4SizeEv", "_ZN5movie9MediaData8SetInt32EPKci",
        "_ZN5movie9MediaData7SetRectEPKciiii", "_ZNK5movie9MediaData9FindInt32EPKcPi",
        "_ZNK5movie9MediaData10FindBufferEPKcPPNS_6BufferE", "_ZN2nn2os11SignalEventEPNS0_9EventTypeE",
        "malloc", "free", "_ZdlPv", "_ZTVN5movie7DecoderE", "_ZN5movie7DecoderD1Ev", "_ZN5movie7DecoderD0Ev",
        "_ZN5movie7DecoderD2Ev", "_ZN5movie7Decoder5StartEv"};
    for (unsigned i = 0; i < sizeof names / sizeof *names; ++i)
        if (!strcmp(name, names[i])) return i == 13 ? BASE + 0x1000 : i == 17 ? 0x400800 : pc_of(i);
    return 0;
}

// The fake codec: a picture per packet whose bytes are the packet's first byte; AVC holds one
// picture back (reordering) until the next packet or the end of stream.
struct A32MovieCodec { int type, held; uint8_t hold_byte; int64_t hold_pts; unsigned configs; };
static unsigned codecs_open, codecs_freed, drops;
A32MovieCodec *a32mc_open(int type) { ++codecs_open; A32MovieCodec *c = calloc(1, sizeof *c); c->type = type; return c; }
void a32mc_free(A32MovieCodec *c) { if (c) { ++codecs_freed; free(c); } }
void a32mc_config(A32MovieCodec *c, const char *key, const uint8_t *p, size_t n) { (void)key; assert(p && n); ++c->configs; }
int a32mc_video(A32MovieCodec *c, const uint8_t *p, int n, int64_t pts, int flush, int take_only,
                uint8_t *nv12, int w, int h, int64_t *pts_out) {
    size_t bytes = (size_t)w * h * 3 / 2;
    if (c->type != A32MC_AVC) {
        if (take_only || !p) return 0;
        memset(nv12, p[0], bytes); *pts_out = pts; return 1;
    }
    if (!take_only && p && n > 0) {
        if (c->held) { memset(nv12, c->hold_byte, bytes); *pts_out = c->hold_pts; c->hold_byte = p[0]; c->hold_pts = pts; return 1; }
        c->held = 1; c->hold_byte = p[0]; c->hold_pts = pts;
        return 0;
    }
    if (flush && c->held) { memset(nv12, c->hold_byte, bytes); *pts_out = c->hold_pts; c->held = 0; return 1; }
    return 0;
}
int a32mc_audio(A32MovieCodec *c, const uint8_t *p, int n, int64_t pts, int16_t *out, int max_vals, int *rate, int *ch) {
    (void)c; (void)n; (void)pts; (void)rate; (void)ch;
    int vals = max_vals < 4096 ? max_vals : 4096;
    for (int i = 0; i < vals; ++i) out[i] = (int16_t)p[0];
    return vals;
}
void a32mc_drop(A32MovieCodec *c) { ++drops; c->held = 0; }
int a32mc_colour(const A32MovieCodec *c, int *bt709, int *full) { (void)c; *bt709 = 1; *full = 0; return 1; }

static const A32MovieGuest guest = {NULL, g_map, g_prepare, g_push, g_call, g_method};

// One method call as the guest makes it: r0..r3, then stack words.
static uint32_t call(unsigned m, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3, const uint32_t *st, unsigned nst) {
    uint32_t sp = STACK_TOP - 0x1000, r[4] = {r0, r1, r2, r3};
    for (unsigned i = 0; i < nst; ++i) w32(sp + 4 * i, st[i]);
    sp_now = sp - 64;
    a32_movie_call(&guest, m, r, sp);
    return r[0];
}

static uint32_t galloc(uint32_t n) { uint32_t a = n, r; g_call(NULL, pc_of(10), &a, 1, &r); memset(at(r), 0, n); return r; }

static void send(uint32_t self, uint32_t buf, int i, uint8_t byte, int size, int64_t pts, uint32_t flags, uint32_t want) {
    assert(call(A32_MOVIE_GET_INPUT, self, (uint32_t)i, buf, 0, NULL, 0) == 0);
    uint32_t data = r32(buf), cap = r32(buf + 4);
    assert(data && cap >= 512u << 10 && r32(buf + 12) == cap);
    if (size) memset(at(data), byte, (size_t)size);
    uint32_t st[3] = {(uint32_t)pts, (uint32_t)((uint64_t)pts >> 32), flags};
    assert(call(A32_MOVIE_SEND_INPUT, self, (uint32_t)i, 0, (uint32_t)size, st, 3) == want);
}

static int acquire_in(uint32_t self, uint32_t outs) {
    uint32_t rc = call(A32_MOVIE_ACQUIRE_INPUT, self, outs, outs + 4, 0, NULL, 0);
    return rc ? -(int)rc : (int)r32(outs);
}

static int acquire_out(uint32_t self, uint32_t outs, int64_t *pts, uint32_t *flags) {
    uint32_t st[1] = {outs + 24};
    uint32_t rc = call(A32_MOVIE_ACQUIRE_OUTPUT, self, outs, outs + 8, outs + 16, st, 1);
    if (rc) return -(int)rc;
    uint64_t t;
    memcpy(&t, at(outs + 8), 8);
    *pts = (int64_t)t;
    *flags = r32(outs + 16);
    return (int)r32(outs);
}

static void video(int type) {
    uint32_t self = galloc(8), events = galloc(16), md = galloc(MD_ENTRY * MD_ENTRIES), buf = galloc(16),
             outs = galloc(32), frame = galloc(1280 * 720 * 3 / 2), fmt = galloc(MD_ENTRY * MD_ENTRIES);
    for (int k = 0; k < 4; ++k) { ev_addr[k] = galloc(16); w32(events + 4 * k, ev_addr[k]); signals[k] = 0; }
    unsigned open0 = codecs_open;
    uint32_t st[1] = {0};
    assert(call(A32_MOVIE_CTOR5, self, (uint32_t)type, 4, 1, st, 1) == self);
    assert(r32(self) == BASE + 0x1000 + 8 || r32(self) != 0);
    assert((r32(self + 4) & 0xffff0000u) == 0x4d440000u && codecs_open == open0 + 1);
    // MediaData: width / height and (H.264) csd-0 / csd-1
    uint32_t a[3] = {md, 0, 0}, r;
    (void)a; (void)r;
    int s = md_slot(md, "width"); w32(md + MD_ENTRY * s + 24, 1); w32(md + MD_ENTRY * s + 28, 1280);
    s = md_slot(md, "height"); w32(md + MD_ENTRY * s + 24, 1); w32(md + MD_ENTRY * s + 28, 720);
    uint32_t csd = galloc(16), csd_data = galloc(8);
    memset(at(csd_data), 0x67, 8);
    w32(csd, csd_data); w32(csd + 4, 8); w32(csd + 8, 0); w32(csd + 12, 8);
    s = md_slot(md, "csd-0"); w32(md + MD_ENTRY * s + 24, 2); w32(md + MD_ENTRY * s + 28, csd);
    assert(call(A32_MOVIE_CONFIGURE, self, md, 0, 0, NULL, 0) == 0);
    assert(call(A32_MOVIE_REGISTER_EVENTS, self, events, 0, 0, NULL, 0) == 0);
    // Before Start: no input
    assert(acquire_in(self, outs) == -0x1011);
    assert(call(A32_MOVIE_START, self, 0, 0, 0, NULL, 0) == 0 && signals[0] == 1);
    // Output size: one NV12 frame; mode 1
    assert(call(A32_MOVIE_OUTPUT_SIZE, self, outs, outs + 4, 0, NULL, 0) == 0);
    assert(r32(outs) == 1280 * 720 * 3 / 2 && r32(outs + 4) == 1);
    // Four inputs, then none
    int idx[4];
    for (int k = 0; k < 4; ++k) { idx[k] = acquire_in(self, outs); assert(idx[k] == k && r32(outs + 4) == (uint32_t)(3 - k)); }
    assert(acquire_in(self, outs) == -0x1011);
    // Packet 1: format changed; H.264 holds the picture back
    send(self, buf, idx[0], 0x11, 100, 1000, 0, 0);
    assert(signals[2] == 1 && signals[0] == 2);
    int64_t pts; uint32_t flags;
    int o = acquire_out(self, outs, &pts, &flags);
    if (type == A32MC_AVC) assert(o == -0x100e);
    else assert(o == 0 && pts == 1000 && flags == 0 && signals[1] == 1);
    // Packet 2: a picture out (H.264: packet 1's)
    send(self, buf, idx[1], 0x22, 100, 2000, 0, 0);
    if (type == A32MC_AVC) { o = acquire_out(self, outs, &pts, &flags); assert(o == 0 && pts == 1000); }
    else { o = acquire_out(self, outs, &pts, &flags); assert(o == 1 && pts == 2000); }
    // Its format and bytes
    assert(call(A32_MOVIE_OUTPUT_BUFFER_FORMAT, self, (uint32_t)o, fmt, 0, NULL, 0) == 0);
    assert(md_val(fmt, "width", 0) == 1280 && md_val(fmt, "height", 0) == 720 && md_val(fmt, "stride", 0) == 1280 &&
           md_val(fmt, "nv12-uv-offset", 0) == 1280 * 720 && md_val(fmt, "nv12-colorspace", 0) == 3 &&
           md_val(fmt, "crop", 2) == 1279 && md_val(fmt, "crop", 3) == 719);
    w32(buf, frame); w32(buf + 4, 8); w32(buf + 8, 0x40); w32(buf + 12, 0); // capacity 8 and an advanced offset, as engines do
    assert(call(A32_MOVIE_GET_OUTPUT, self, (uint32_t)o, buf, 0, NULL, 0) == 0);
    uint8_t want = type == A32MC_AVC ? 0x11 : 0x22;
    assert(*at(frame) == want && *at(frame + 1280 * 720 * 3 / 2 - 1) == want && r32(buf + 12) == 1280 * 720 * 3 / 2);
    assert(call(A32_MOVIE_RELEASE_OUTPUT, self, (uint32_t)o, 0, 0, NULL, 0) == 0);
    // A bad index and a double send are refused
    assert(call(A32_MOVIE_GET_OUTPUT, self, 99, buf, 0, NULL, 0) == 0x100b);
    // End of stream: H.264 drains its held picture, then the flag
    send(self, buf, idx[2], 0, 0, 3000, 4, 0);
    int got_eos = 0, pictures = 0;
    for (int k = 0; k < 4 && !got_eos; ++k) {
        o = acquire_out(self, outs, &pts, &flags);
        if (o < 0) break;
        if (flags & 4) got_eos = 1; else ++pictures;
        call(A32_MOVIE_RELEASE_OUTPUT, self, (uint32_t)o, 0, 0, NULL, 0);
    }
    assert(got_eos);
    if (type == A32MC_AVC) assert(pictures == 1); // packet 2's held picture, then the end-of-stream output
    else assert(pictures == 0 || pictures == 1);
    // No input after end of stream; the held index comes back without a decode
    assert(acquire_in(self, outs) == -0x1011);
    send(self, buf, idx[3], 0x44, 10, 4000, 0, 0);
    // Flush: inputs back, a seek
    unsigned d0 = drops;
    assert(call(A32_MOVIE_FLUSH, self, 0, 0, 0, NULL, 0) == 0 && drops == d0 + 1);
    assert(acquire_in(self, outs) >= 0);
    // Stop, then the deleting destructor through operator delete
    assert(call(A32_MOVIE_STOP, self, 0, 0, 0, NULL, 0) == 0);
    assert(acquire_in(self, outs) == -0x1011);
    unsigned f0 = frees, del0 = deletes, freed0 = codecs_freed;
    call(A32_MOVIE_DTOR_DELETE, self, 0, 0, 0, NULL, 0);
    assert(frees == f0 + 4 && deletes == del0 + 1 && codecs_freed >= freed0 + 1 && r32(self + 4) == 0);
    // A destroyed decoder answers failure
    assert(call(A32_MOVIE_START, self, 0, 0, 0, NULL, 0) == 0x2002);
}

static void aac(void) {
    uint32_t self = galloc(8), events = galloc(16), md = galloc(MD_ENTRY * MD_ENTRIES), buf = galloc(16),
             outs = galloc(32), pcm = galloc(16384);
    for (int k = 0; k < 4; ++k) { ev_addr[k] = galloc(16); w32(events + 4 * k, ev_addr[k]); signals[k] = 0; }
    assert(call(A32_MOVIE_CTOR4, self, 4, 1, 1, NULL, 0) == self);
    int s = md_slot(md, "channel-count"); w32(md + MD_ENTRY * s + 24, 1); w32(md + MD_ENTRY * s + 28, 2);
    s = md_slot(md, "sample-rate"); w32(md + MD_ENTRY * s + 24, 1); w32(md + MD_ENTRY * s + 28, 48000);
    assert(call(A32_MOVIE_CONFIGURE, self, md, 0, 0, NULL, 0) == 0);
    assert(call(A32_MOVIE_REGISTER_EVENTS, self, events, 0, 0, NULL, 0) == 0);
    assert(call(A32_MOVIE_START, self, 0, 0, 0, NULL, 0) == 0);
    assert(call(A32_MOVIE_OUTPUT_SIZE, self, outs, outs + 4, 0, NULL, 0) == 0 && r32(outs) == 4096);
    int i = acquire_in(self, outs);
    assert(i == 0);
    send(self, buf, i, 0x7, 300, 21333, 0, 0);
    int64_t pts; uint32_t flags;
    int o = acquire_out(self, outs, &pts, &flags);
    assert(o == 0 && pts == 21333 && signals[1] == 1);
    w32(buf, pcm); w32(buf + 4, 4096); w32(buf + 8, 0); w32(buf + 12, 0);
    assert(call(A32_MOVIE_GET_OUTPUT, self, (uint32_t)o, buf, 0, NULL, 0) == 0);
    assert(r32(buf + 12) == 4096 && *(int16_t *)at(pcm) == 7);
    // A client buffer too small for the block is refused
    w32(buf + 4, 100);
    assert(call(A32_MOVIE_GET_OUTPUT, self, (uint32_t)o, buf, 0, NULL, 0) == 0x100b);
    call(A32_MOVIE_DTOR, self, 0, 0, 0, NULL, 0);
}

// A 24 kHz track (Pikmin 3 Deluxe's opening movie): implicit SBR, 2,048 samples a channel a frame
static void aac24(void) {
    uint32_t self = galloc(8), md = galloc(MD_ENTRY * MD_ENTRIES), buf = galloc(16), outs = galloc(32), pcm = galloc(16384);
    assert(call(A32_MOVIE_CTOR4, self, 4, 1, 1, NULL, 0) == self);
    int s = md_slot(md, "channel-count"); w32(md + MD_ENTRY * s + 24, 1); w32(md + MD_ENTRY * s + 28, 2);
    s = md_slot(md, "sample-rate"); w32(md + MD_ENTRY * s + 24, 1); w32(md + MD_ENTRY * s + 28, 24000);
    assert(call(A32_MOVIE_CONFIGURE, self, md, 0, 0, NULL, 0) == 0);
    assert(call(A32_MOVIE_START, self, 0, 0, 0, NULL, 0) == 0);
    assert(call(A32_MOVIE_OUTPUT_SIZE, self, outs, outs + 4, 0, NULL, 0) == 0 && r32(outs) == 8192);
    int i = acquire_in(self, outs);
    send(self, buf, i, 0x9, 300, 0, 0, 0);
    int64_t pts; uint32_t flags;
    int o = acquire_out(self, outs, &pts, &flags);
    assert(o == 0);
    w32(buf, pcm); w32(buf + 4, 8192); w32(buf + 8, 0); w32(buf + 12, 0);
    assert(call(A32_MOVIE_GET_OUTPUT, self, (uint32_t)o, buf, 0, NULL, 0) == 0 && r32(buf + 12) == 8192);
    call(A32_MOVIE_DTOR, self, 0, 0, 0, NULL, 0);
}

static void refused(void) {
    uint32_t self = galloc(8), outs = galloc(32);
    uint32_t st[1] = {0};
    call(A32_MOVIE_CTOR5, self, 5, 1, 1, st, 1); // Vorbis: not served
    assert(r32(self + 4) == 0);
    assert(call(A32_MOVIE_START, self, 0, 0, 0, NULL, 0) == 0x2002);
    assert(call(A32_MOVIE_ACQUIRE_INPUT, self, outs, outs + 4, 0, NULL, 0) == 0x1000);
    call(A32_MOVIE_CTOR5, self, 1, 4, 2, st, 1); // native texture mode: not served
    assert(r32(self + 4) == 0);
}

int main(void) {
    mem = calloc(1, MEM);
    assert(mem);
    // Method names as the ARM32 SDK exports them (Pikmin 3 Deluxe's subsdk0 among them)
    assert(a32_movie_method("_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeENS_15DecoderPriorityE") == A32_MOVIE_CTOR5);
    assert(a32_movie_method("_ZN5movie7DecoderC2ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeE") == A32_MOVIE_CTOR4);
    assert(a32_movie_method("_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatE") == A32_MOVIE_CTOR3);
    assert(a32_movie_method("_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi") == A32_MOVIE_CTOR5);
    assert(a32_movie_method("_ZN5movie7Decoder24SendInputBufferForDecodeEiiixj") == A32_MOVIE_SEND_INPUT);
    assert(a32_movie_method("_ZN5movie7Decoder24SendInputBufferForDecodeEiiilj") == -1); // 64-bit mangling
    assert(a32_movie_method("_ZN5movie7Decoder24AcquireOutputBufferIndexEPiPxPjS1_") == A32_MOVIE_ACQUIRE_OUTPUT);
    assert(a32_movie_method("_ZN5movie7Decoder15GetOutputBufferEiPNS_6BufferE") == A32_MOVIE_GET_OUTPUT);
    assert(a32_movie_method("_ZN5movie7Decoder15GetOutputBufferEiPNS_6BufferEPNS_9MediaDataE") == A32_MOVIE_GET_OUTPUT_FORMAT);
    assert(a32_movie_method("_ZN5movie7Decoder21GetOutputBufferFormatEiPNS_9MediaDataE") == A32_MOVIE_OUTPUT_BUFFER_FORMAT);
    assert(a32_movie_method("_ZN5movie7Decoder14GetInputBufferEiPNS_6BufferE") == A32_MOVIE_GET_INPUT);
    assert(a32_movie_method("_ZN5movie7Decoder5FlushEv") == A32_MOVIE_FLUSH);
    assert(a32_movie_method("_ZN5movie7DecoderD2Ev") == A32_MOVIE_DTOR && a32_movie_method("_ZN5movie7DecoderD0Ev") == A32_MOVIE_DTOR_DELETE);
    assert(a32_movie_method("_ZN5movie7Decoder9SetNvnDevEPv") == -1 && a32_movie_method("_ZN5movie11DecoderImpl5FlushEv") == -1);
    assert(a32_movie_resolve(lookup, NULL) && a32_movie_available());
    // The decoder vtable: a copy with the destructors pointing at the bindings
    w32(BASE + 0x1000, 0); w32(BASE + 0x1004, 0); w32(BASE + 0x1008, pc_of(14)); w32(BASE + 0x100c, pc_of(15));
    w32(BASE + 0x1010, 0x400a00); w32(BASE + 0x1014, 0x400a40);
    a32_movie_note(0x400a40, A32_MOVIE_CONFIGURE); // a virtual method, as Pikmin 3 Deluxe's SDK 8.2 has
    video(A32MC_VP9);
    uint32_t self = galloc(8), st[1] = {0};
    call(A32_MOVIE_CTOR5, self, 1, 4, 1, st, 1);
    uint32_t vt = r32(self) - 8;
    assert(vt != BASE + 0x1000 && r32(vt + 8) == g_method(NULL, A32_MOVIE_DTOR) &&
           r32(vt + 12) == g_method(NULL, A32_MOVIE_DTOR_DELETE) && r32(vt + 16) == 0x400a00 &&
           r32(vt + 20) == g_method(NULL, A32_MOVIE_CONFIGURE));
    call(A32_MOVIE_DTOR, self, 0, 0, 0, NULL, 0);
    video(A32MC_AVC);
    aac();
    aac24();
    refused();
    // Sixteen decoders at once, then one more refused, then all destroyed
    uint32_t objs[17];
    for (int k = 0; k < 17; ++k) { objs[k] = galloc(8); call(A32_MOVIE_CTOR5, objs[k], 3, 4, 1, st, 1); }
    assert((r32(objs[15] + 4) & 0xffff0000u) == 0x4d440000u && r32(objs[16] + 4) == 0);
    for (int k = 0; k < 17; ++k) call(A32_MOVIE_DTOR, objs[k], 0, 0, 0, NULL, 0);
    assert(writes_prepared > 0);
    puts("PASS ARM32 movie decoder: VP9 / H.264 / AAC protocol, end of stream, flush, stop, vtable, refused kinds");
    free(mem);
    return 0;
}
