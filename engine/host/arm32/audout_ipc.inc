// ARM32 audout:u service: IAudioOutManager and IAudioOut. Included by audren_ipc.inc, which
// owns the shared session, parsing and reply code, with the instance lock held.
// PN builds play each stream on the host's PCM output (dm_pcmout_*, hle_audio.c). An appended
// buffer is checked against readable guest memory and its PCM copied into a host block at once,
// so the output never reads guest memory. A block the output has played releases the game's
// buffer (its tag); Stop and Flush (when stopped) release every buffer not yet played. The buffer event ticks every 5 ms while the stream is started; a wake with
// nothing released is harmless, the SDK asks again. The Auto commands (2, 3, 7, 8) are the same
// calls: these sessions advertise no pointer buffer, so their X/C alternatives arrive empty
// (audio_parse refuses any other) and the A/B descriptors carry the data.
#ifdef NX_ARM32_PREPARED
#include "audout_rate.h"
enum {
    AOUT_BUFFERS = 32,           // nn::audio's AudioOutBufferCountMax
    AOUT_BUFFER_MAX = 4u << 20,
    AOUT_BUFFER_INFO = 0x28,     // AudioOutBuffer: next, buffer, capacity, size, offset (u64 each)
    AOUT_RATE_UNSUPPORTED = 153 | (3u << 9),
    AOUT_BUFFERS_FULL = 153 | (8u << 9),
    AOUT_CHANNELS_UNSUPPORTED = 153 | (10u << 9),
    AOUT_BAD_BUFFER = 153 | (42u << 9),
};
typedef struct {
    AudioBlock block;            // first: the output hands back &block
    uint64_t tag;
    uint64_t in_size;            // the game's bytes (the block may be resampled: audout_rate.h)
    int queued;
} AudioOutSlot;
struct AudioOutStream {
    void *out;
    uint32_t channels, volume_bits;
    int started;
    uint64_t played;             // samples per channel of the released buffers
    unsigned queued, nreleased, refused, bad, odd_offsets;
    uint64_t released[AOUT_BUFFERS];
    AudioOutSlot slot[AOUT_BUFFERS];
    AoutRate rate;
    double stretch_min, stretch_max;
};
typedef struct AudioOutStream AudioOutStream;

static void audout_release(AudioOutStream *s, AudioOutSlot *k) {
    s->played += k->in_size / (2u * s->channels);
    free(k->block.ptr);
    k->block = (AudioBlock){0};
    k->queued = 0;
    --s->queued;
    s->released[s->nreleased++] = k->tag; // queued + nreleased never exceeds AOUT_BUFFERS
}

static void audout_collect(AudioOutStream *s) {
    for (AudioBlock *b; (b = dm_pcmout_released(s->out));) {
        for (unsigned i = 0; i < AOUT_BUFFERS; ++i)
            if (&s->slot[i].block == b && s->slot[i].queued) {
                audout_release(s, &s->slot[i]);
                break;
            }
    }
}

static void audout_free(AudioObject *obj) {
    AudioOutStream *s = obj->stream;
    if (!s) return;
    obj->stream = NULL;
    dm_pcmout_close(s->out); // the output holds no block after its close
    if (s->rate.target > 0)
        fprintf(stderr, "[a32] audout:u rate matching at close: target %.0f ms queued, level %.0f ms, played %+.2f %% to %+.2f %% slower\n",
                s->rate.target / 48.0, s->rate.level / 48.0, s->stretch_min * 100, s->stretch_max * 100);
    for (unsigned i = 0; i < AOUT_BUFFERS; ++i) free(s->slot[i].block.ptr);
    free(s);
}

static void audout_name(NxArm32 *h, const uint8_t *desc) {
    uint32_t len = rd(desc), addr = rd(desc + 4);
    if (!len) return;
    if (len > 0x100) len = 0x100;
    uint8_t *out = h->window + addr;
    a32_guest_write_prepare(out, len);
    memset(out, 0, len);
    memcpy(out, "DeviceOut", len < sizeof "DeviceOut" ? len - 1 : sizeof "DeviceOut");
}

static int audout_manager(NxArm32 *h, AudioSession *a, const AudioRequest *q, AudioReply *reply, uint32_t *rc) {
    int automatic = q->cmd == 2 || q->cmd == 3;
    if (q->cmd == 0 || q->cmd == 2) { // ListAudioOuts(Auto)
        if (q->pid || q->copies || q->nx || q->na || q->nb != 1 || q->nc > (unsigned)automatic || q->bytes ||
            !audio_buffer(h, q->receive, 0, 1)) return 0;
        audout_name(h, q->receive);
        reply->data[0] = rd(q->receive) >= 0x100;
        reply->count = 1;
        return 1;
    }
    // OpenAudioOut: parameter (rate, u16 channels, reserved) and the applet resource user ID,
    // the process handle, the device name in (A) and the name opened (B).
    if ((q->cmd != 1 && q->cmd != 3) || !q->pid || q->copies != 1 || q->nx > (unsigned)automatic ||
        q->nc > (unsigned)automatic || q->na != 1 || q->nb != 1 ||
        q->bytes != 16 || rd(q->handles) != 0xffff8001u ||
        !audio_buffer(h, q->send, 0, 0) || !audio_buffer(h, q->receive, 0, 1)) return 0;
    uint32_t rate = rd(q->in), channels = rd(q->in + 4) & 0xffff;
    if (!channels) channels = 2;
    if (rate && rate != 48000) {
        *rc = AOUT_RATE_UNSUPPORTED;
        return 1;
    }
    if (channels != 1 && channels != 2 && channels != 6) {
        *rc = AOUT_CHANNELS_UNSUPPORTED;
        return 1;
    }
    AudioOutStream *s = calloc(1, sizeof *s);
    if (!s) {
        *rc = NO_RESOURCES;
        return 1;
    }
    s->channels = channels;
    s->volume_bits = 0x3f800000u; // 1.0f
    const char *rate_env = getenv("DM_A32_AOUT_RATE");
    s->rate.off = rate_env && !strcmp(rate_env, "0");
    s->out = dm_pcmout_open((int)channels);
    AudioObject stream = {.kind = AUDIO_OUT, .rate = 48000, .stream = s};
    *rc = audio_child(h, a, stream, reply);
    if (*rc) {
        audout_free(&stream);
        return 1;
    }
    audout_name(h, q->receive);
    reply->data[0] = 48000;
    reply->data[1] = channels;
    reply->data[2] = 2; // PCM16
    reply->data[3] = 1; // stopped
    reply->count = 4;
    fprintf(stderr, "[a32] audout:u OpenAudioOut %u Hz, %u channels, on the host's output\n",
            rate ? rate : 48000, channels);
    return 1;
}

static void audout_tick(NxArm32 *h, AudioObject *obj) {
    uint64_t next = obj->started ? monotonic_ns() + AUDIO_FRAME_NS : 0;
    for (unsigned i = 0; i < EVENTS; ++i)
        if (h->events[i].renderer == obj) h->events[i].next_tick = next;
    pthread_cond_broadcast(&h->changed);
}

static int audout_append(NxArm32 *h, AudioObject *obj, const AudioRequest *q, uint32_t *rc) {
    AudioOutStream *s = obj->stream;
    if (!audio_buffer(h, q->send, AOUT_BUFFER_INFO, 0)) return 0;
    const uint8_t *info = h->window + rd(q->send + 4);
    uint64_t data = read_u64(info + 8), capacity = read_u64(info + 16);
    uint64_t size = read_u64(info + 24), offset = read_u64(info + 32), tag = read_u64(q->in);
    const uint8_t *pcm = NULL;
    // An offset that does not fit the buffer is not a real one: Pikmin 3 Deluxe's ARM32 SDK left
    // 0x1d000000 there in a 0x18000-byte buffer (its second movie) and aborted at the refusal.
    // The data then starts at the buffer, as on the other buffers it sends (offset 0).
    if (offset > capacity || size > capacity - offset) {
        if (size <= capacity && s->odd_offsets++ < 4)
            fprintf(stderr, "[a32] audout:u buffer 0x%llx: offset 0x%llx does not fit its capacity 0x%llx: played from its start\n",
                    (unsigned long long)data, (unsigned long long)offset, (unsigned long long)capacity);
        if (size <= capacity) offset = 0;
    }
    int good = offset <= capacity && size <= capacity - offset && size <= AOUT_BUFFER_MAX &&
               !(size % (2u * s->channels)) && (!size || (pcm = audio_readable(h, data + offset, size)));
    if (!good) { // answered as an error: the guest thread goes on
        if (s->bad++ < 4) fprintf(stderr, "[a32] audout:u buffer 0x%llx+0x%llx (offset 0x%llx, capacity 0x%llx) refused\n",
                (unsigned long long)data, (unsigned long long)size, (unsigned long long)offset,
                (unsigned long long)capacity);
        *rc = AOUT_BAD_BUFFER;
        return 1;
    }
    audout_collect(s);
    if (s->queued + s->nreleased >= AOUT_BUFFERS) {
        *rc = AOUT_BUFFERS_FULL;
        return 1;
    }
    AudioOutSlot *k = s->slot;
    while (k->queued) ++k;
    uint64_t queued = 0;
    for (unsigned i = 0; i < AOUT_BUFFERS; ++i)
        if (s->slot[i].queued) queued += s->slot[i].in_size;
    uint32_t frame = 2u * s->channels;
    if (size) aout_rate_update(&s->rate, (double)(queued / frame));
    size_t n = (size_t)(size / frame), cap = size ? aout_rate_max(n) * frame : 0;
    void *copy = size ? malloc(cap) : NULL;
    if (size && !copy) {
        *rc = NO_RESOURCES;
        return 1;
    }
    uint64_t out_size = size ? (uint64_t)aout_rate_process(&s->rate, (const int16_t *)pcm, n, s->channels, copy) * frame : 0;
    if (s->rate.stretch < s->stretch_min) s->stretch_min = s->rate.stretch;
    if (s->rate.stretch > s->stretch_max) s->stretch_max = s->rate.stretch;
    if (size && s->rate.target > 0 && (s->rate.appends == AOUT_RATE_LAST || !(s->rate.appends % 512)))
        fprintf(stderr, "[a32] audout:u rate matching: %.0f ms queued (target %.0f ms), playing %+.2f %% slower\n",
                s->rate.level / 48.0, s->rate.target / 48.0, s->rate.stretch * 100);
    *k = (AudioOutSlot){{copy, out_size, out_size}, tag, size, 1};
    ++s->queued;
    if (!size || !dm_pcmout_append(s->out, &k->block)) {
        if (size && !s->refused++) fprintf(stderr, "[a32] audout:u the host output refused a block: released unplayed\n");
        audout_release(s, k);
    }
    return 1;
}

static int audout_stream(NxArm32 *h, const AudioRequest *q, AudioReply *reply, uint32_t *rc) {
    AudioObject *obj = q->object;
    AudioOutStream *s = obj->stream;
    if (!s) return 0;
    int automatic = q->cmd == 7 || q->cmd == 8;
    if (q->nx > (unsigned)automatic || q->nc > (unsigned)automatic) return 0;
    if (q->cmd == 3 || q->cmd == 7) { // AppendAudioOutBuffer(Auto)
        if (q->na != 1 || q->nb || q->bytes != 8) return 0;
        return audout_append(h, obj, q, rc);
    }
    if (q->cmd == 5 || q->cmd == 8) { // GetReleasedAudioOutBuffers(Auto)
        if (q->na || q->nb != 1 || q->bytes || !audio_buffer(h, q->receive, 0, 1)) return 0;
        audout_collect(s);
        uint32_t room = rd(q->receive) / 8, n = s->nreleased < room ? s->nreleased : room;
        uint8_t *out = h->window + rd(q->receive + 4);
        if (n) {
            a32_guest_write_prepare(out, n * 8u);
            for (uint32_t i = 0; i < n; ++i) audio_wr64(out + 8 * i, s->released[i]);
            s->nreleased -= n;
            memmove(s->released, s->released + n, s->nreleased * sizeof *s->released);
        }
        reply->data[0] = n;
        reply->count = 1;
        return 1;
    }
    if (q->na || q->nb) return 0;
    uint32_t want = q->cmd == 6 ? 8u : q->cmd == 12 ? 4u : 0u;
    if (q->bytes != want) return 0;
    switch (q->cmd) {
    case 0: reply->data[0] = !s->started; break; // GetAudioOutState: 0 started, 1 stopped
    case 1: case 2: // Start, Stop: a stop releases every buffer not yet played
        if (q->cmd == 1 && !s->started) dm_pcmout_start(s->out);
        if (q->cmd == 2 && s->started) dm_pcmout_stop(s->out);
        s->started = obj->started = q->cmd == 1;
        audout_tick(h, obj);
        return 1;
    case 4: { // RegisterBufferEvent
        GuestEvent *event = audio_event(h, obj, reply, rc);
        if (event && obj->started) event->next_tick = monotonic_ns() + AUDIO_FRAME_NS;
        return 1;
    }
    case 6: { // ContainsAudioOutBuffer
        uint64_t tag = read_u64(q->in);
        audout_collect(s);
        reply->data[0] = 0;
        for (unsigned i = 0; i < AOUT_BUFFERS; ++i)
            if (s->slot[i].queued && s->slot[i].tag == tag) reply->data[0] = 1;
        break;
    }
    case 9: audout_collect(s); reply->data[0] = s->queued; break;
    case 10: // GetAudioOutPlayedSampleCount
        audout_collect(s);
        reply->data[0] = (uint32_t)s->played;
        reply->data[1] = (uint32_t)(s->played >> 32);
        reply->count = 2;
        return 1;
    case 11: // FlushAudioOutBuffers: when stopped, every queued buffer is released
        reply->data[0] = (uint32_t)dm_pcmout_flush(s->out);
        audout_collect(s);
        break;
    case 12: s->volume_bits = rd(q->in); return 1;
    case 13: reply->data[0] = s->volume_bits; break;
    default: return 0;
    }
    reply->count = 1;
    return 1;
}
#else
static int audout_manager(NxArm32 *h, AudioSession *a, const AudioRequest *q, AudioReply *reply, uint32_t *rc) {
    (void)h, (void)a, (void)q, (void)reply, (void)rc;
    return 0;
}
static int audout_stream(NxArm32 *h, const AudioRequest *q, AudioReply *reply, uint32_t *rc) {
    (void)h, (void)q, (void)reply, (void)rc;
    return 0;
}
#endif
