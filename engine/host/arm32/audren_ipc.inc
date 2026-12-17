// ARM32 audren:u service. Included by runtime.c with the instance lock held.
// Plain sessions own one interface. Clones share the domain and its object IDs.
#ifdef NX_ARM32_PREPARED
// The renderer's voices are mixed on the CPU by the host's shared mixer (../audren_mix.c) and played on the host's PCM output,
// one frame per 5 ms by its own render thread, as hle_audren_svc.c does for an SDK with no renderer of its own. Played samples and
// consumed wave buffers then come from what was rendered. PN_A32_AUDIO=0 keeps the silent, clock-counted voices instead.
// Lock order: instance lock, then a mixer's mu. The render thread takes only mu and reads guest memory through pointers that
// an update resolved under the instance lock; memory_service drops them (audio_memory_change) before a page can go away.
#include "../audren_mix.h"
#include <stdatomic.h>
void *dm_pcmout_open(int ch);
void dm_pcmout_close(void *k);
void dm_pcmout_start(void *k);
void dm_pcmout_stop(void *k);
int dm_pcmout_flush(void *k);
int dm_pcmout_append(void *k, void *b);
void *dm_pcmout_released(void *k);
void dm_pcmout_wait(void *k, int ms);

enum { MIXER_BLOCKS = 8 };
typedef struct { void *ptr; uint64_t cap, size; } AudioBlock; // the host output's block (hle_audren.c's gbuf)
struct AudioMixer {
    pthread_mutex_t mu; // core: updates and memory drops write it, the render thread reads it
    am_core core;
    NxArm32 *h;
    pthread_t thread;
    atomic_int open, started;
    atomic_uint_fast64_t frames;
    unsigned unreadable; // wave buffers whose memory the host does not read
    int16_t pcm[MIXER_BLOCKS][AM_FRAME_MAX * 2];
    AudioBlock blocks[MIXER_BLOCKS];
};
typedef struct AudioMixer AudioMixer;

// Audio data stays readable until memory_service changes it: the heap, pinned transfers and moved
// stacks (a32_mem_access), and the loaded modules' readable segments. Thread stacks and TLS are not used.
static const uint8_t *audio_readable(NxArm32 *h, uint64_t addr, uint64_t size) {
    int ok = addr <= UINT32_MAX && size && size <= (uint64_t)UINT32_MAX + 1 - addr &&
             size <= UINT32_MAX && a32_mem_access(&h->memory, (uint32_t)addr, (uint32_t)size, 0);
    for (size_t i = 0; !ok && addr <= UINT32_MAX && size <= UINT32_MAX && i < h->count; ++i)
        for (size_t j = 0; !ok && j < 3; ++j) {
            const Segment *seg = &h->banks[i].readable[j];
            ok = (seg->flags & R) && contains(h->banks[i].info.base + seg->va, seg->mem, (uint32_t)addr, (uint32_t)size);
        }
    return ok ? h->window + addr : NULL;
}

static const uint8_t *audio_guest(void *ctx, uint64_t addr, uint64_t size) {
    AudioMixer *m = ctx;
    const uint8_t *p = audio_readable(m->h, addr, size);
    if (p) return p;
    if (!m->unreadable++)
        fprintf(stderr, "[a32] audren:u wave memory 0x%llx+0x%llx is not readable: the buffer is released unplayed\n",
                (unsigned long long)addr, (unsigned long long)size);
    return NULL;
}

// One block per 5 ms by the clock, 0.5 % fast so the output's queue fills and then paces the thread (hle_audren_svc.c ren_tick).
static void *audio_mixer_main(void *arg) {
    AudioMixer *m = arg;
    const uint64_t frame = AUDIO_FRAME_NS;
    void *out = dm_pcmout_open(2);
    AudioBlock *idle[MIXER_BLOCKS];
    int nidle = MIXER_BLOCKS;
    for (int i = 0; i < MIXER_BLOCKS; ++i) {
        m->blocks[i] = (AudioBlock){m->pcm[i], sizeof m->pcm[i], 0};
        idle[i] = &m->blocks[i];
    }
    dm_pcmout_start(out);
    uint64_t next = monotonic_ns();
    int was = 0;
    while (atomic_load(&m->open)) {
        if (!atomic_load(&m->started)) {
            was = 0;
            struct timespec ts = {0, (long)frame};
            nanosleep(&ts, NULL);
            continue;
        }
        if (!was) {
            next = monotonic_ns();
            was = 1;
        }
        int held = 0;
        while (!nidle) {
            AudioBlock *b = dm_pcmout_released(out);
            if (b) {
                idle[nidle++] = b;
                break;
            }
            held = 1;
            dm_pcmout_wait(out, 10);
            if (!atomic_load(&m->open)) break;
        }
        if (!nidle) break;
        uint64_t t = monotonic_ns();
        if (t > next + frame * MIXER_BLOCKS) next = t;
        else if (held && t > next) next = t;
        else if (next > t) {
            struct timespec ts = {(time_t)((next - t) / 1000000000u), (long)((next - t) % 1000000000u)};
            nanosleep(&ts, NULL);
        }
        next += frame - frame / 200;
        AudioBlock *b = idle[--nidle];
        pthread_mutex_lock(&m->mu);
        int n = am_render(&m->core, b->ptr);
        pthread_mutex_unlock(&m->mu);
        b->size = (uint64_t)n * 4;
        if (!dm_pcmout_append(out, b)) idle[nidle++] = b;
        atomic_fetch_add(&m->frames, 1);
    }
    dm_pcmout_close(out);
    return NULL;
}

static AudioMixer *audio_mixer_new(NxArm32 *h, const AudioObject *obj) {
    const char *env = getenv("PN_A32_AUDIO");
    if ((env && !strcmp(env, "0")) || !obj->voice_count) return NULL;
    AudioMixer *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    m->core.v = calloc(obj->voice_count, sizeof *m->core.v);
    m->core.res = calloc(AM_RES_MAX, sizeof *m->core.res);
    m->core.rate = (int32_t)obj->rate;
    m->core.samples = (int32_t)obj->samples;
    m->core.nv = (int)obj->voice_count;
    m->core.resolve = audio_guest;
    m->core.resolve_ctx = m;
    m->h = h;
    atomic_init(&m->open, 1);
    atomic_init(&m->started, 0);
    atomic_init(&m->frames, 0);
    if (m->core.v && m->core.res && !pthread_mutex_init(&m->mu, NULL)) {
        if (!pthread_create(&m->thread, NULL, audio_mixer_main, m)) return m;
        pthread_mutex_destroy(&m->mu);
    }
    free(m->core.v);
    free(m->core.res);
    free(m);
    return NULL;
}

static void audout_free(AudioObject *obj);

// Every host resource of an audio object: a renderer's mixer and thread, an audout:u stream's output.
static void audio_mixer_free(AudioObject *obj) {
    audout_free(obj);
    AudioMixer *m = obj->mixer;
    if (!m) return;
    obj->mixer = NULL;
    atomic_store(&m->open, 0);
    pthread_join(m->thread, NULL);
    pthread_mutex_destroy(&m->mu);
    free(m->core.v);
    free(m->core.res);
    free(m);
}

// Drop every queued wave buffer in guest memory that a heap shrink, a permission
// change to none, or a stack map/unmap is about to take away.
static void audio_memory_change(NxArm32 *h, unsigned id, const uint32_t *r) {
    uint64_t addr = 0, size = 0;
    if (id == 1 && r[1] < h->memory.heap) addr = ARM32_HEAP_START + (uint64_t)r[1], size = h->memory.heap - r[1];
    else if (id == 2 && !(r[2] & 1)) addr = r[0], size = r[1];
    else if (id == 4) addr = r[1], size = r[2];
    else if (id == 5) addr = r[0], size = r[2];
    if (!size) return;
    for (unsigned i = 0; i < SM_SLOTS; ++i)
        for (unsigned j = 0; j < SM_SLOTS; ++j) {
            AudioMixer *m = h->audio[i].objects[j].mixer;
            if (!m) continue;
            pthread_mutex_lock(&m->mu);
            am_forget(&m->core, addr, size);
            pthread_mutex_unlock(&m->mu);
        }
}
#else
static void audio_mixer_free(AudioObject *obj) { (void)obj; }
static void audio_memory_change(NxArm32 *h, unsigned id, const uint32_t *r) { (void)h, (void)id, (void)r; }
#endif

static uint32_t audio_open_session(NxArm32 *h, AudioSession *shared, AudioObject root, uint32_t *handle) {
    for (unsigned i = 0; !shared && i < SM_SLOTS; ++i)
        if (!h->audio[i].refs) shared = &h->audio[i];
    if (!shared) return NO_RESOURCES;
    uint32_t rc = new_session(h, AUDIO_SERVICE, NULL, handle);
    if (rc) return rc;
    if (!shared->refs) {
        root.id = shared->next_id = 1;
        shared->objects[0] = root;
    }
    ++shared->refs;
    sm_session(h, *handle)->audio = shared;
    return 0;
}

static void audio_close_object(NxArm32 *h, AudioObject *obj) {
    if (!obj->id) return;
    for (unsigned i = 0; i < EVENTS; ++i) {
        GuestEvent *event = &h->events[i];
        if (event->renderer != obj) continue;
        event->renderer = NULL;
        event->next_tick = 0;
    }
    if (obj->work && release_transfer(h, obj->work))
        fail_locked(h, "ARM32 audio transfer restore failure");
    audio_mixer_free(obj);
    free(obj->voices);
    *obj = (AudioObject){0};
}

static void audio_release(NxArm32 *h, SmSession *s) {
    AudioSession *a = s->audio;
    s->audio = NULL;
    if (--a->refs) return;
    for (unsigned i = 0; i < SM_SLOTS; ++i) audio_close_object(h, &a->objects[i]);
    *a = (AudioSession){0};
}

typedef struct {
    uint32_t cmd, version, bytes;
    unsigned pid, copies, nx, na, nb, nc;
    const uint8_t *in, *handles, *send, *receive;
    int domain, control;
    AudioObject *object;
} AudioRequest;

// Only map-alias data buffers are supported. Advertise zero pointer storage so
// auto-select clients use A/B and leave their X/C alternatives empty.
static int audio_parse(AudioSession *a, const uint8_t *msg, AudioRequest *q) {
    uint32_t header = rd(msg), meta = rd(msg + 4);
    unsigned type = header & 0xffff, words = meta & 0x3ff, pos = 8;
    q->control = type == 5 || type == 7;
    q->domain = a->domain && !q->control;
    q->nx = (header >> 16) & 15;
    q->na = (header >> 20) & 15;
    q->nb = (header >> 24) & 15;
    unsigned mode = (meta >> 10) & 15;
    if (mode && (mode < 3 || mode > 4)) return 0;
    q->nc = mode ? mode - 2 : 0;
    if (type < 4 || type > 7 || header >> 28 || (meta & 0x7fffc000) ||
        q->nx > 1 || q->na > 1 || q->nb > 2 || q->nc > q->nb) return 0;
    if (meta >> 31) {
        unsigned special = rd(msg + pos);
        q->pid = special & 1;
        q->copies = (special >> 1) & 15;
        if (!special || special >> 5 || q->copies > 2) return 0;
        pos += 4 + q->pid * 8;
        q->handles = msg + pos;
        pos += q->copies * 4;
    }
    if (q->nx && read_u64(msg + pos)) return 0;
    pos += q->nx * 8;
    q->send = msg + pos;
    pos += q->na * 12;
    q->receive = msg + pos;
    pos += q->nb * 12;
    unsigned end = pos + words * 4;
    if (words < 8 || end + q->nc * 8 > 0x100) return 0;
    for (unsigned i = 0; i < q->nc; ++i)
        if (read_u64(msg + end + 8 * i)) return 0;
    // Two u16 output pointer sizes fit in one trailing word.
    if (q->nc) {
        uint32_t mask = q->nc == 1 ? 0xffffu : UINT32_MAX;
        if (words < 9 || (rd(msg + end - 4) & mask)) return 0;
        --words;
    }
    pos = (pos + 15) & ~15u;
    unsigned id = 1;
    uint32_t domain_header = 0;
    if (q->domain) {
        domain_header = rd(msg + pos);
        id = rd(msg + pos + 4);
        pos += 16;
    }
    if (!id) return 0;
    for (unsigned i = 0; i < SM_SLOTS; ++i)
        if (a->objects[i].id == id) q->object = &a->objects[i];
    if (!q->object && !q->control) return 0;
    if (q->domain) {
        if (domain_header == 2 && words == 8 && !(header >> 16) && !(meta >> 31)) return 2;
        if (words < 12 || (domain_header & 0xffff) != 1 ||
            domain_header >> 16 != (words - 8) * 4) return 0;
        words -= 4;
    }
    if (rd(msg + pos) != 0x49434653 || rd(msg + pos + 4) > 1) return 0;
    q->version = rd(msg + pos + 4);
    q->cmd = rd(msg + pos + 8);
    q->in = msg + pos + 16;
    q->bytes = (words - 8) * 4;
    return 1;
}

typedef struct {
    uint32_t move, copy, child, data[4], count;
} AudioReply;

static uint32_t audio_child(NxArm32 *h, AudioSession *a, AudioObject child, AudioReply *reply) {
    if (!a->domain) return audio_open_session(h, NULL, child, &reply->move);
    if (a->next_id == UINT32_MAX) return NO_RESOURCES;
    for (unsigned i = 1; i < SM_SLOTS; ++i) {
        if (a->objects[i].id) continue;
        child.id = reply->child = ++a->next_id;
        a->objects[i] = child;
        return 0;
    }
    return NO_RESOURCES;
}

// A malformed request follows the normal unsupported path. Resource failures
// are kernel results, with no partially published object or handle.
static int audio_manager(NxArm32 *h, AudioSession *a, const AudioRequest *q, AudioReply *reply, uint32_t *rc) {
    if (q->nx || q->na || q->nb) return 0;
    if ((q->cmd == 2 && q->bytes == 8) || (q->cmd == 4 && q->bytes == 16)) {
        if (q->pid || q->copies) return 0;
        *rc = audio_child(h, a, (AudioObject){.kind = AUDIO_DEVICE}, reply);
        return 1;
    }
    // The wire parameter is 0x34 bytes. Its revision precedes the alignment
    // padding for the two u64 fields of OpenAudioRenderer.
    int open = q->cmd == 0 && q->bytes == 0x48 && q->pid && q->copies == 2;
    int size = q->cmd == 1 && q->bytes == 0x34 && !q->pid && !q->copies;
    if (!open && !size) return 0;
    const uint8_t *p = q->in;
    uint32_t rate = rd(p), samples = rd(p + 4), revision = rd(p + 0x30);
    size_t need = ar_work_budget(p, revision);
#ifdef NX_ARM32_PREPARED
    fprintf(stderr, "[a32] audren:u revision=0x%08x rate=%u samples=%u work=%zu\n",
            revision, rate, samples, need);
#endif
    if (!need || need > ARM32_HEAP_SIZE || (rate != 48000 && rate != 32000) || samples != rate / 200)
        return 0;
    if (size) {
        reply->data[0] = (uint32_t)need;
        reply->count = 2;
        return 1;
    }
    uint32_t handle = rd(q->handles);
    uint64_t bytes = read_u64(p + 0x38);
    if (!handle || rd(q->handles + 4) != 0xffff8001u || bytes < need || bytes % A32_PAGE) return 0;
    Transfer *work = NULL;
    for (unsigned i = 0; i < TRANSFERS; ++i)
        if (h->transfer[i].handle == handle) work = &h->transfer[i];
    if (!work || bytes > work->bytes) return 0;
    uint32_t submixes = rd(p + 0x0c), voices = rd(p + 0x10), sinks = rd(p + 0x14), effects = rd(p + 0x18);
    if (voices > 1024) return 0;
    AudioVoice *voice_state = NULL;
    if (voices) {
        voice_state = calloc(voices, sizeof *voice_state);
        if (!voice_state) {
            *rc = NO_RESOURCES;
            return 1;
        }
    }
    AudioObject renderer = {.kind = AUDIO_RENDERER, .rate = rate, .samples = samples,
        .mix_buffers = rd(p + 8), .submixes = submixes, .voice_count = voices,
        .sink_count = sinks, .effect_count = effects, .revision = revision,
        .voices = voice_state, .work = work, .limit = 100};
#ifdef NX_ARM32_PREPARED
    renderer.mixer = audio_mixer_new(h, &renderer);
    fprintf(stderr, "[a32] audren:u renderer voices %s\n", renderer.mixer ? "mixed to the device" : "silent (counted by the clock)");
#endif
    *rc = audio_child(h, a, renderer, reply);
    if (!*rc) ++work->refs;
    else {
        audio_mixer_free(&renderer);
        free(voice_state);
    }
    return 1;
}

static int audio_buffer(NxArm32 *h, const uint8_t *desc, unsigned minimum, int write) {
    uint32_t len = rd(desc), addr = rd(desc + 4), flags = rd(desc + 8);
    if ((flags != 0 && flags != 1 && flags != 3) || len < minimum) return 0;
    if (!len) return !addr;
    if (addr < active->tls + 0x100 && (uint64_t)addr + len > active->tls) return 0;
    return guest_bytes(h, addr, len, write);
}

static GuestEvent *audio_event(NxArm32 *h, AudioObject *renderer, AudioReply *reply, uint32_t *rc) {
    uint32_t handles[3];
    *rc = create_event(h, handles);
    if (*rc) return NULL;
    GuestEvent *event = event_for(h, handles[2]);
    event->writer = 0; // The service owns the signal source.
    event->renderer = renderer;
    reply->copy = event->reader;
    return event;
}

static int audio_device(NxArm32 *h, const AudioRequest *q, AudioReply *reply, uint32_t *rc) {
    if (q->cmd == 1 || q->cmd == 2 || q->cmd == 7 || q->cmd == 8) {
        int set = q->cmd == 1 || q->cmd == 7;
        int automatic = q->cmd == 7 || q->cmd == 8;
        if (q->nb || q->na != 1 || q->nx > (unsigned)automatic || q->bytes != (set ? 4u : 0u) ||
            !audio_buffer(h, q->send, 0x100, 0))
            return 0;
        if (set) {
            h->audio_volume_bits = rd(q->in);
            h->audio_volume_set = 1;
        } else {
            reply->data[0] = h->audio_volume_set ? h->audio_volume_bits : 0x3f800000u; // 1.0f
            reply->count = 1;
        }
        return 1;
    }
    if (q->bytes || q->nx || q->na) return 0;
    if (q->cmd == 5 && !q->nb) {
        reply->data[0] = 2;
        reply->count = 1;
        return 1;
    }
    if ((q->cmd == 11 || q->cmd == 12) && !q->nb) {
        audio_event(h, NULL, reply, rc);
        return 1;
    }
    int list = q->cmd == 0 || q->cmd == 6;
    if ((!list && q->cmd != 3 && q->cmd != 10) || q->nb != 1 ||
        !audio_buffer(h, q->receive, 0x100, 1)) return 0;
    uint8_t *out = h->window + rd(q->receive + 4);
#ifdef NX_ARM32_PREPARED
    a32_guest_write_prepare(out, 0x100);
#endif
    memset(out, 0, 0x100);
    memcpy(out, "AudioBuiltInSpeakerOutput", sizeof "AudioBuiltInSpeakerOutput");
    if (list) {
        reply->data[0] = 1;
        reply->count = 1;
    }
    return 1;
}

static void audio_wr32(uint8_t *dst, uint32_t v) { memcpy(dst, &v, 4); }
static void audio_wr64(uint8_t *dst, uint64_t v) { memcpy(dst, &v, 8); }

static uint64_t audio_advance_frames(AudioObject *obj) {
    if (!obj->started) return 0;
    uint64_t now = monotonic_ns();
    if (!obj->last_frame_ns) {
        obj->last_frame_ns = now;
        return 0;
    }
    if (now <= obj->last_frame_ns) return 0;
    uint64_t delta = (now - obj->last_frame_ns) / AUDIO_FRAME_NS;
    if (!delta) return 0;
    if (delta > 200) {
        delta = 200;
        obj->last_frame_ns = now;
    } else {
        obj->last_frame_ns += delta * AUDIO_FRAME_NS;
    }
    obj->elapsed_frames += delta;
    return delta;
}

static void audio_voice_update(const AudioObject *obj, AudioVoice *v, const uint8_t *vin,
                               uint8_t *vout, uint64_t delta_frames) {
    uint8_t is_new = vin[8], in_use = vin[9], play = vin[0x0a];
    if (is_new || !in_use) {
        memset(v, 0, sizeof *v);
        if (!in_use) return;
    }
    uint32_t rate = rd(vin + 0x0c);
    float pitch;
    memcpy(&pitch, vin + 0x1c, 4);
    if (!(pitch > 0.0f && pitch < 16.0f)) pitch = 1.0f;
    v->use = 1;
    v->play = play;
    v->rate = rate ? rate : obj->rate;
    v->pitch = pitch;

    for (unsigned k = 0; k < 4; ++k) {
        const uint8_t *wb = vin + 0x60 + 0x38 * k;
        if (wb[0x1a] || v->valid[k]) continue;
        uint64_t addr = read_u64(wb), size = read_u64(wb + 8);
        int32_t start = (int32_t)rd(wb + 0x10), end = (int32_t)rd(wb + 0x14);
        if (!addr && !size && end <= start) continue;
        if (addr && size && start >= 0 && end > start) {
            uint32_t span = (uint32_t)(end - start);
            if (!v->valid[v->idx]) v->idx = k;
            v->valid[k] = 1;
            v->remain[k] = span;
            v->len[k] = span;
            v->loop[k] = wb[0x18] ? 1 : 0;
        } else {
            ++v->consumed;
        }
    }

    if (v->play == 0 && delta_frames) {
        double step = (double)delta_frames * (double)obj->samples *
                      ((double)v->rate / (double)obj->rate) * (double)v->pitch + v->frac;
        uint64_t whole = step > 0.0 ? (uint64_t)step : 0;
        v->frac = step - (double)whole;
        for (unsigned guard = 0; whole && guard < 16; ++guard) {
            if (!v->valid[v->idx]) {
                unsigned k = 1;
                while (k < 4 && !v->valid[(v->idx + k) & 3u]) ++k;
                if (k == 4) { v->frac = 0.0; break; }
                v->idx = (v->idx + k) & 3u;
            }
            uint32_t rem = v->remain[v->idx];
            if (whole < rem) {
                v->remain[v->idx] = rem - (uint32_t)whole;
                v->played += whole;
                whole = 0;
                break;
            }
            v->played += rem;
            whole -= rem;
            if (v->loop[v->idx] && v->len[v->idx]) {
                uint32_t span = v->len[v->idx];
                v->played += (whole / span) * span;
                whole %= span;
                v->remain[v->idx] = span - (uint32_t)whole;
                v->played += whole;
                whole = 0;
                break;
            }
            v->valid[v->idx] = 0;
            ++v->consumed;
            v->idx = (v->idx + 1u) & 3u;
        }
    }

    if (v->play == 1) {
        for (unsigned k = 0; k < 4; ++k) {
            if (!v->valid[k]) continue;
            v->valid[k] = 0;
            ++v->consumed;
        }
        v->played = 0;
        v->frac = 0.0;
        v->idx = 0;
    }

    audio_wr64(vout, v->played);
    audio_wr32(vout + 8, v->consumed);
    audio_wr32(vout + 12, 0);
}

static int audio_update(NxArm32 *h, AudioObject *obj, const AudioRequest *q) {
    if (q->bytes || q->na != 1 || q->nb != 2 ||
        (q->cmd == 4 && (q->nx || q->nc)) ||
        !audio_buffer(h, q->send, 0x40, 0) || !audio_buffer(h, q->receive, 0x40, 1) ||
        !audio_buffer(h, q->receive + 12, 0, 1)) return 0;

    uint32_t in_len = rd(q->send), in_addr = rd(q->send + 4);
    uint32_t out_len = rd(q->receive), out_addr = rd(q->receive + 4);
    if ((uint64_t)in_addr < (uint64_t)out_addr + out_len &&
        (uint64_t)out_addr < (uint64_t)in_addr + in_len) return 0;

    unsigned rev_num = (obj->revision >> 24) - 0x30u;
    const uint8_t *in = h->window + in_addr;
    uint32_t ih[16];
    for (unsigned i = 0; i < 16; ++i) ih[i] = rd(in + 4 * i);

    uint32_t beh = ih[1], pools = ih[2], voices = ih[3], vres = ih[4];
    uint32_t effects = ih[5], mixes = ih[6], sinks = ih[7], perf = ih[8], split = ih[9];
    uint64_t in_sum = 0x40ull + beh + pools + voices + vres + effects + mixes + sinks + perf + split;

    uint32_t mix_hdr = (rev_num >= 7 && mixes) ? 0x20u : 0u;
    int mixes_ok = mixes >= mix_hdr && (mixes - mix_hdr) % 0x930 == 0;
    uint32_t nmx = mixes_ok ? (mixes - mix_hdr) / 0x930 : 0;

    int header_ok = rev_num >= 1 && rev_num <= 8 &&
                    ih[0] == obj->revision &&
                    !ih[10] && !ih[11] && !ih[12] && !ih[13] && !ih[14] &&
                    in_sum == ih[15] && ih[15] <= in_len &&
                    (beh == 0 || beh == 0x10) &&
                    pools % 0x20 == 0 && voices % 0x170 == 0 && vres % 0x70 == 0 &&
                    effects % 0xc0 == 0 && mixes_ok && sinks % 0x140 == 0 &&
                    (perf == 0 || perf == 0x10);

    uint32_t np = pools / 0x20, nvo = voices / 0x170, nres = vres / 0x70;
    uint32_t ne = effects / 0xc0, ns = sinks / 0x140;
    uint32_t render_info = rev_num >= 5 ? 0x10u : 0u;
    uint64_t out_total = 0x40ull + (uint64_t)np * 0x10 + (uint64_t)nvo * 0x10 +
                         (uint64_t)ne * 0x10 + (uint64_t)ns * 0x20 + 0x10ull + 0xb0ull + render_info;

    if (!header_ok || np > 4096 || nvo > obj->voice_count || nres > obj->voice_count ||
        ne > obj->effect_count || nmx > obj->submixes + 1 || ns > obj->sink_count ||
        out_total != out_len) {
#ifdef NX_ARM32_PREPARED
        fprintf(stderr,
                "[a32] audren:u update rejected rev=0x%08x hdr=0x%08x beh=%u pools=%u voices=%u vres=%u "
                "effects=%u mixes=%u sinks=%u perf=%u split=%u rsv=%u total=%u in=%u out=%u want_out=%llu "
                "(open sub=%u vo=%u sk=%u ef=%u)\n",
                obj->revision, ih[0], beh, pools, voices, vres, effects, mixes, sinks, perf, split,
                ih[10], ih[15], in_len, out_len, (unsigned long long)out_total,
                obj->submixes, obj->voice_count, obj->sink_count, obj->effect_count);
#endif
        return 0;
    }

    uint64_t delta_frames = audio_advance_frames(obj);
    uint8_t *ob = h->window + out_addr;
#ifdef NX_ARM32_PREPARED
    a32_guest_write_prepare(ob, (size_t)out_total);
#endif
    memset(ob, 0, (size_t)out_total);

    uint32_t oh[16] = {
        obj->revision, 0xb0u, np * 0x10u, nvo * 0x10u, 0, ne * 0x10u, 0, ns * 0x20u,
        0x10u, 0, render_info, 0, 0, 0, 0, (uint32_t)out_total
    };
    for (unsigned i = 0; i < 16; ++i) audio_wr32(ob + 4 * i, oh[i]);

    size_t o_pool = 0x40u + beh;
    size_t o_voice = o_pool + pools + vres;
    uint8_t *o = ob + 0x40u;

    for (uint32_t k = 0; k < np; ++k, o += 0x10) {
        uint32_t st = rd(in + o_pool + (size_t)k * 0x20 + 0x10);
        st = st == 4 ? 5 : st == 2 ? 3 : st;
        audio_wr32(o, st);
    }
#ifdef NX_ARM32_PREPARED
    AudioMixer *mx = obj->mixer;
    if (mx) {
        size_t o_mix = o_voice + voices + effects + split, o_sink = o_mix + mixes;
        pthread_mutex_lock(&mx->mu);
        am_channel_resources(&mx->core, in + o_pool + pools, nres);
        for (uint32_t k = 0; k < nvo; ++k, o += 0x10)
            if (am_voice_update(&mx->core, (int)k, in + o_voice + (size_t)k * 0x170, o))
                fprintf(stderr, "[a32] audren:u voice %u has sample format %u, which is not mixed\n", k, mx->core.v[k].fmt);
        am_mixes(&mx->core, in + o_mix + mix_hdr, nmx, mix_hdr != 0);
        am_sinks(&mx->core, in + o_sink, ns);
        pthread_mutex_unlock(&mx->mu);
    } else
#endif
    for (uint32_t k = 0; k < nvo; ++k, o += 0x10)
        audio_voice_update(obj, &obj->voices[k], in + o_voice + (size_t)k * 0x170, o, delta_frames);

    // EffectOut (ne * 0x10), SinkOut (ns * 0x20), PerformanceOut (0x10), and BehaviorOut (0xb0) stay zero.
    o += (size_t)ne * 0x10 + (size_t)ns * 0x20 + 0x10u + 0xb0u;
    if (render_info) audio_wr64(o, obj->elapsed_frames);

    if (obj->update_logged < 3) ++obj->update_logged;
#ifdef NX_ARM32_PREPARED
    if (obj->update_logged == 1) {
        fprintf(stderr,
                "[a32] audren:u update ok rev=0x%08x pools=%u voices=%u vres=%u effects=%u mixes=%u "
                "sinks=%u split=%u perf=%u in=%u out=%u\n",
                obj->revision, np, nvo, nres, ne, nmx, ns, split, perf, in_len, out_len);
    }
#endif
    return 1;
}

static int audio_renderer(NxArm32 *h, const AudioRequest *q, AudioReply *reply, uint32_t *rc) {
    AudioObject *obj = q->object;
    if (q->cmd == 4 || q->cmd == 10) return audio_update(h, obj, q);
    if (q->nx || q->na || q->nb || q->bytes != (q->cmd == 8 ? 4u : 0u)) return 0;
    switch (q->cmd) {
    case 0: reply->data[0] = obj->rate; break;
    case 1: reply->data[0] = obj->samples; break;
    case 2: reply->data[0] = obj->mix_buffers; break;
    case 3: reply->data[0] = !obj->started; break;
    case 5: case 6: {
        int start = q->cmd == 5;
        if (!start) audio_advance_frames(obj);
        else if (!obj->started) obj->last_frame_ns = monotonic_ns();
        obj->started = start;
#ifdef NX_ARM32_PREPARED
        if (obj->mixer) atomic_store(&obj->mixer->started, start);
#endif
        if (!start) obj->last_frame_ns = 0;
        uint64_t next = obj->started ? monotonic_ns() + AUDIO_FRAME_NS : 0;
        for (unsigned i = 0; i < EVENTS; ++i)
            if (h->events[i].renderer == obj) h->events[i].next_tick = next;
        pthread_cond_broadcast(&h->changed);
        return 1;
    }
    case 7: {
        GuestEvent *event = audio_event(h, obj, reply, rc);
        if (event && obj->started) event->next_tick = monotonic_ns() + AUDIO_FRAME_NS;
        return 1;
    }
    case 8: obj->limit = rd(q->in); return 1;
    case 9: reply->data[0] = obj->limit; break;
    default: return 0;
    }
    reply->count = 1;
    return 1;
}

#include "audout_ipc.inc"

static int audio_request(NxArm32 *h, SmSession *s, uint32_t *r, const uint8_t *msg) {
    AudioSession *a = s->audio;
    AudioRequest q = {0};
    int parsed = audio_parse(a, msg, &q);
    uint8_t *tls = h->window + active->tls;
    if (parsed == 2) {
        audio_close_object(h, q.object);
        memset(tls, 0, 8);
        r[0] = 0;
        return 1;
    }
    AudioReply out = {0};
    uint32_t rc = 0;
    int ok = 0;
    if (parsed && q.control) {
        if (!q.pid && !q.copies && !q.na && !q.nb && !q.nx) {
            if (!q.cmd && !q.bytes && !a->domain) {
                a->domain = 1;
                out.data[0] = 1;
                out.count = 1;
                ok = 1;
            } else if (q.cmd == 3 && !q.bytes) {
                out.count = 1; // QueryPointerBufferSize
                ok = 1;
            } else if ((q.cmd == 2 && !q.bytes) || (q.cmd == 4 && q.bytes == 4)) {
                rc = audio_open_session(h, a, (AudioObject){0}, &out.move);
                ok = 1;
            }
        }
    } else if (parsed && q.object->kind == AUDIO_MANAGER) {
        ok = audio_manager(h, a, &q, &out, &rc);
    } else if (parsed && q.object->kind == AUDIO_OUT_MANAGER) {
        ok = audout_manager(h, a, &q, &out, &rc);
    } else if (parsed && !q.copies && !q.pid) {
        ok = q.object->kind == AUDIO_RENDERER ? audio_renderer(h, &q, &out, &rc)
           : q.object->kind == AUDIO_OUT      ? audout_stream(h, &q, &out, &rc)
                                              : audio_device(h, &q, &out, &rc);
    }
#ifdef NX_ARM32_PREPARED
    int quiet = ok && !rc && parsed && !q.control &&
                ((q.object->kind == AUDIO_RENDERER && (q.cmd == 4 || q.cmd == 10)) ||
                 (q.object->kind == AUDIO_OUT && q.cmd != 1 && q.cmd != 2 && q.cmd != 4)) &&
                q.object->update_logged > (q.object->kind == AUDIO_OUT ? 64 : 2);
    if (ok && !rc && parsed && !q.control && q.object->kind == AUDIO_OUT && q.object->update_logged <= 64)
        ++q.object->update_logged;
    if (!quiet) {
        AudioKind root = a->objects[0].kind;
        const char *service = root == AUDIO_OUT_MANAGER || root == AUDIO_OUT ? "audout:u" : "audren:u";
        const char *kind = !parsed ? "layout" : q.control ? "control" :
                           q.object->kind == AUDIO_MANAGER || q.object->kind == AUDIO_OUT_MANAGER ? "manager" :
                           q.object->kind == AUDIO_RENDERER ? "renderer" :
                           q.object->kind == AUDIO_OUT ? "stream" : "device";
        fprintf(stderr, "[a32] %s %s cmd=%u domain=%d bytes=%u type=%u words=%u pid=%u copies=%u X=%u A=%u B=%u C=%u %s rc=0x%x out %u: %08x %08x\n",
                service, kind, q.cmd, q.domain, q.bytes, rd(msg) & 0xffff, rd(msg + 4) & 0x3ff,
                q.pid, q.copies, q.nx, q.na, q.nb, q.nc,
                ok ? "handled" : "unsupported", rc, out.count, out.data[0], out.data[1]);
    }
#endif
    if (!ok) return 0;
    r[0] = rc;
    if (rc) return 1;
    unsigned special = out.copy || out.move;
    uint32_t reply[16] = {0, 8 + 4 * q.domain + out.count + !!out.child};
    if (special) {
        reply[1] |= 0x80000000u;
        reply[2] = out.copy ? 2 : 32;
        reply[3] = out.copy ? out.copy : out.move;
    }
    unsigned cm = q.domain ? 8 : 4;
    if (q.domain) reply[4] = !!out.child;
    reply[cm] = 0x4f434653;
    reply[cm + 1] = q.version;
    memcpy(reply + cm + 4, out.data, out.count * 4);
    if (out.child) reply[cm + 4 + out.count] = out.child;
    memcpy(tls, reply, (2 + 2 * special + (reply[1] & 0x3ff)) * 4);
    return 1;
}
