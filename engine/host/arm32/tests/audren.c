// Synthetic HIPC packets only. No SDK or game code runs in this test.
#include "../runtime.c"
#include <assert.h>

static NxArm32 h;
static uint32_t msg[64], *tls;
enum { WORK = 0x61d000, PIN = 8 << 20 };
static const uint32_t input = ARM32_HEAP_START + PIN, output = ARM32_HEAP_START + PIN + 4096;

static size_t expect_write_len = 256;
void a32_guest_write_prepare(void *p, size_t n) { assert(p == h.window + output && n == expect_write_len); }
static int any_overlap_query; // renderer_mix shrinks the heap
int a32_pool_overlaps(const A32Bindings *b, uint32_t addr, uint32_t size) {
    assert(b == &h.bindings && (any_overlap_query || (addr == ARM32_HEAP_START && size == PIN)));
    return 0;
}

// The host's PCM output. For the render thread every block is refused, so it is idle again at once.
// For audout:u (pcm_hold) blocks are held until the test plays one (pcm_play) and handed back after.
static int pcm_opened, pcm_closed, pcm_hold, pcm_started;
static atomic_int pcm_appended;
static AudioBlock *pcm_held[8], *pcm_done[8];
static unsigned pcm_nheld, pcm_ndone;
void *dm_pcmout_open(int ch) { assert(ch == 2); ++pcm_opened; return &pcm_opened; }
void dm_pcmout_close(void *k) {
    assert(k == &pcm_opened);
    ++pcm_closed;
    pcm_nheld = pcm_ndone = 0;
}
static int pcm_playing;
void dm_pcmout_start(void *k) { assert(k == &pcm_opened); ++pcm_started; pcm_playing = 1; }
int dm_pcmout_append(void *k, void *b) {
    AudioBlock *block = b;
    assert(k == &pcm_opened);
    if (pcm_hold) {
        assert(pcm_nheld < 8 && block->size && block->ptr);
        pcm_held[pcm_nheld++] = block;
        return 1;
    }
    assert(block->size == 240 * 4);
    atomic_fetch_add(&pcm_appended, 1);
    return 0;
}
void *dm_pcmout_released(void *k) {
    assert(k == &pcm_opened);
    if (!pcm_ndone) return NULL;
    AudioBlock *b = pcm_done[0];
    memmove(pcm_done, pcm_done + 1, --pcm_ndone * sizeof *pcm_done);
    return b;
}
void dm_pcmout_stop(void *k) {
    assert(k == &pcm_opened);
    pcm_playing = 0;
    while (pcm_nheld) {
        pcm_done[pcm_ndone++] = pcm_held[0];
        memmove(pcm_held, pcm_held + 1, --pcm_nheld * sizeof *pcm_held);
    }
}
int dm_pcmout_flush(void *k) {
    if (pcm_playing) return 0;
    dm_pcmout_stop(k);
    return 1;
}
static void pcm_play(void) {
    assert(pcm_nheld);
    pcm_done[pcm_ndone++] = pcm_held[0];
    memmove(pcm_held, pcm_held + 1, --pcm_nheld * sizeof *pcm_held);
}
void dm_pcmout_wait(void *k, int ms) { (void)k; (void)ms; }

static void packet(unsigned type, unsigned id, unsigned cmd, unsigned words, uint32_t transfer) {
    memset(msg, 0, sizeof msg);
    msg[0] = type;
    msg[1] = 8 + words + (id ? 4 : 0);
    unsigned at = 4;
    if (transfer) {
        msg[1] |= 0x80000000;
        msg[2] = 5;
        msg[5] = transfer;
        msg[6] = 0xffff8001;
        at = 8;
    }
    if (id) {
        msg[at] = ((16 + 4 * words) << 16) | 1;
        msg[at + 1] = id;
        at += 4;
    }
    msg[at] = 0x49434653;
    msg[at + 2] = cmd;
    if (words == 13 || words == 18) {
        // The same fixture and independent REV8 budget as t_audren_work.c.
        uint32_t params[18] = {48000,240,132,19,138,1,16,0,0,85,1800,0,0x38564552,0,WORK};
        memcpy(msg + at + 4, params, words * 4);
    }
}

static void send_packet(uint32_t handle, int accepted, uint32_t result) {
    uint32_t regs[4] = {handle, 1, 2, 3};
    memcpy(tls, msg, sizeof msg);
    assert(send_sm(&h, regs) == accepted);
    assert(regs[0] == (accepted ? result : handle));
    assert(regs[1] == 1 && regs[2] == 2 && regs[3] == 3);
    if (!accepted || result) assert(!memcmp(msg, tls, sizeof msg));
}

static uint32_t call(uint32_t handle, unsigned id) {
    send_packet(handle, 1, 0);
    uint32_t *cm = tls + (id ? 8 : 4);
    assert(cm[0] == 0x4f434653 && !cm[2]);
    return cm[4];
}

static uint32_t manager(uint32_t sm) {
    packet(4, 0, 1, 2, 0);
    memcpy(msg + 8, "audren:u", 8);
    call(sm, 0);
    assert(tls[2] == 32 && tls[3]);
    return tls[3];
}

static void device_and_capacity(uint32_t sm) {
    uint32_t m = manager(sm);
    packet(4, 0, 2, 2, 0);
    call(m, 0);
    uint32_t device = tls[3];
    packet(4, 0, 5, 0, 0);
    assert(call(device, 0) == 2);
    // One B descriptor and an empty C alternative. Only the first half of
    // the last raw word contains a pointer size. Padding can be nonzero.
    memset(msg, 0, sizeof msg);
    msg[0] = 0x01000004;
    msg[1] = (3 << 10) | 9;
    msg[2] = 255;
    msg[3] = output;
    msg[8] = 0x49434653;
    msg[10] = 6;
    msg[13] = 0xbeef0000;
    memset(h.window + output, 0xa5, 257);
    send_packet(device, 0, 0);
    msg[2] = 256;
    msg[13] |= 1;
    send_packet(device, 0, 0);
    assert(h.window[output] == 0xa5);
    msg[13] &= 0xffff0000;
    assert(call(device, 0) == 1);
    assert(!strcmp((char *)h.window + output, "AudioBuiltInSpeakerOutput"));
    assert(!h.window[output+255] && h.window[output+256] == 0xa5);
    close_session(&h, sm_session(&h, device));
    uint32_t clients[SM_SLOTS - 2];
    for (unsigned i = 0; i < SM_SLOTS - 2; ++i) clients[i] = manager(sm);
    send_packet(sm, 1, NO_RESOURCES);
    for (unsigned i = 0; i < SM_SLOTS - 2; ++i) close_session(&h, sm_session(&h, clients[i]));
    close_session(&h, sm_session(&h, m));
}

static uint32_t query_device_event(uint32_t handle, unsigned type, unsigned id, unsigned cmd) {
    packet(type, id, cmd, 0, 0);
    unsigned at = id ? 8 : 4;
    msg[at + 1] = 1; // verify CMIF version echo
    call(handle, id);
    assert(tls[1] == (0x80000000u | (8u + 4u * !!id)));
    assert(tls[2] == 2 && tls[3]);
    if (id) assert(!tls[4]);
    assert(tls[at + 1] == 1);
    uint32_t ev = tls[3];
    GuestEvent *e = event_for(&h, ev);
    assert(e && e->reader == ev && !e->writer && !e->signaled && !e->next_tick && !e->renderer && !e->vsync_addr);
    assert(change_event(&h, 0x11, ev) == BAD_HANDLE);
    assert(change_event(&h, 0x17, ev) == BAD_STATE);
    refresh_tick(e, UINT64_MAX);
    assert(!e->signaled && !e->next_tick);
    return ev;
}

static void device_events(uint32_t sm, unsigned domain) {
    uint32_t m = manager(sm);
    if (domain) {
        packet(5, 0, 0, 0, 0);
        assert(call(m, 0) == 1);
    }
    // Match the observed Thor type=6 manager cmd=4 (bytes=16) device open.
    packet(6, domain, 4, 4, 0);
    uint32_t id = call(m, domain);
    uint32_t dev = domain ? m : tls[3];
    assert(domain ? (id == 2 && tls[4] == 1) : (!id && tls[2] == 32 && dev));

    uint32_t out_ev = query_device_event(dev, 6, id, 12);
    uint32_t in_ev = query_device_event(dev, domain ? 4 : 6, id, 11);
    assert(out_ev != in_ev);

    // Malformed cmd 11/12 requests and unsupported device commands must fail cleanly.
    const unsigned cmds[2] = {12, 11};
    for (unsigned ci = 0; ci < 2; ++ci) {
        unsigned cmd = cmds[ci];
        packet(6, id, cmd, 1, 0); // nonzero payload
        send_packet(dev, 0, 0);
        memset(msg, 0, sizeof msg);
        msg[0] = 6; // valid HIPC PID packet rejected by device dispatch
        msg[1] = 0x80000000u | (8u + 4u * !!id);
        msg[2] = 1;
        unsigned at = 8;
        if (id) { msg[at] = (16u << 16) | 1; msg[at + 1] = id; at += 4; }
        msg[at] = 0x49434653; msg[at + 2] = cmd;
        send_packet(dev, 0, 0);
        memset(msg, 0, sizeof msg);
        msg[0] = 0x01000006; // unexpected B descriptor
        msg[1] = 8 + (id ? 4 : 0);
        msg[2] = 256; msg[3] = output;
        at = 8;
        if (id) { msg[at] = (16u << 16) | 1; msg[at + 1] = id; at += 4; }
        msg[at] = 0x49434653; msg[at + 2] = cmd;
        send_packet(dev, 0, 0);
        msg[0] = 0x00100006; // unexpected A descriptor
        send_packet(dev, 0, 0);
        memset(msg, 0, sizeof msg);
        msg[0] = 0x00010006; // unexpected X descriptor
        msg[1] = 8 + (id ? 4 : 0);
        at = 4;
        if (id) { msg[at] = (16u << 16) | 1; msg[at + 1] = id; at += 4; }
        msg[at] = 0x49434653; msg[at + 2] = cmd;
        send_packet(dev, 0, 0);
        memset(msg, 0, sizeof msg);
        msg[0] = 6; // unexpected input copy handle
        msg[1] = 0x80000000u | (8 + (id ? 4 : 0));
        msg[2] = 2; msg[3] = out_ev;
        at = 4;
        if (id) { msg[at] = (16u << 16) | 1; msg[at + 1] = id; at += 4; }
        msg[at] = 0x49434653; msg[at + 2] = cmd;
        send_packet(dev, 0, 0);
    }
    packet(6, id, 13, 0, 0); // unsupported device command
    send_packet(dev, 0, 0);

    // Fill remaining EVENTS slots and confirm NO_RESOURCES leaves TLS unchanged.
    uint32_t extra[EVENTS];
    unsigned nextra = 0;
    while (nextra < EVENTS - 2) extra[nextra++] = query_device_event(dev, 6, id, 12);
    packet(6, id, 12, 0, 0);
    send_packet(dev, 1, NO_RESOURCES);
    packet(6, id, 11, 0, 0);
    send_packet(dev, 1, NO_RESOURCES);
    for (unsigned i = 0; i < nextra; ++i) assert(!close_object(&h, extra[i]));
    uint32_t recovered = query_device_event(dev, 6, id, 12);
    assert(!close_object(&h, recovered));

    // Closing IAudioDevice before its events leaves event handles valid until closed.
    if (domain) {
        memset(msg, 0, sizeof msg);
        msg[0] = 4; msg[1] = 8; msg[4] = 2; msg[5] = id;
        send_packet(dev, 1, 0);
        packet(6, id, 12, 0, 0);
        send_packet(dev, 0, 0);
    } else {
        close_session(&h, sm_session(&h, dev));
    }
    assert(event_for(&h, out_ev) && event_for(&h, in_ev));
    assert(!close_object(&h, out_ev) && close_object(&h, out_ev) == BAD_HANDLE);
    assert(!close_object(&h, in_ev) && close_object(&h, in_ev) == BAD_HANDLE);
    for (unsigned i = 0; i < EVENTS; ++i) assert(!h.events[i].writer && !h.events[i].reader);
    close_session(&h, sm_session(&h, m));
}

static void volume_packet(unsigned type, unsigned id, unsigned cmd, int with_x,
                          uint32_t len, uint32_t addr, uint32_t flags, int has_val, uint32_t val) {
    memset(msg, 0, sizeof msg);
    msg[0] = type | (with_x ? 0x00010000u : 0u) | 0x00100000u; // optional X[0], A[0]
    msg[1] = 8u + (has_val ? 1u : 0u) + (id ? 4u : 0u);
    unsigned a = with_x ? 4u : 2u;
    msg[a] = len;
    msg[a + 1] = addr;
    msg[a + 2] = flags;
    unsigned at = 8u; // raw starts at byte 20 (no X) or 28 (with X) -> aligned to byte 32 (word 8)
    if (id) {
        msg[at] = ((16u + (has_val ? 4u : 0u)) << 16) | 1u;
        msg[at + 1] = id;
        at += 4u;
    }
    msg[at] = 0x49434653u;
    msg[at + 2] = cmd;
    if (has_val) msg[at + 4] = val;
}

static void device_volume(uint32_t sm, unsigned domain) {
    memset(h.window + input, 0, 0x100);
    memcpy(h.window + input, "AudioBuiltInSpeakerOutput", sizeof "AudioBuiltInSpeakerOutput");
    h.audio_volume_set = 0;
    h.audio_volume_bits = 0;

    uint32_t m1 = manager(sm);
    if (domain) {
        packet(5, 0, 0, 0, 0);
        assert(call(m1, 0) == 1);
    }
    packet(6, domain, 4, 4, 0);
    uint32_t id1 = call(m1, domain);
    uint32_t dev1 = domain ? m1 : tls[3];

    // Default volume is 1.0f (0x3f800000) via both auto (cmd 8) and non-auto (cmd 2).
    volume_packet(6, id1, 8, 1, 0x100, input, 1, 0, 0);
    assert(call(dev1, id1) == 0x3f800000u);
    volume_packet(4, id1, 2, 0, 0x100, input, 0, 0, 0);
    assert(call(dev1, id1) == 0x3f800000u);

    // Observed Thor request: cmd 7 (SetAudioDeviceOutputVolumeAuto, type=6, bytes=4, X=1, A=1).
    volume_packet(6, id1, 7, 1, 0x100, input, 1, 1, 0x3f000000u); // 0.5f
    call(dev1, id1);

    // Malformed requests must be rejected without modifying the stored volume.
    volume_packet(6, id1, 7, 1, 255, input, 1, 1, 0x3e000000u); // short A buffer
    send_packet(dev1, 0, 0);
    volume_packet(6, id1, 7, 1, 0x100, active->tls, 1, 1, 0x3e000000u); // TLS overlap
    send_packet(dev1, 0, 0);
    volume_packet(6, id1, 7, 1, 0x100, input, 2, 1, 0x3e000000u); // bad flags
    send_packet(dev1, 0, 0);
    volume_packet(6, id1, 7, 1, 0x100, 0, 1, 1, 0x3e000000u); // unmapped address
    send_packet(dev1, 0, 0);
    volume_packet(6, id1, 7, 1, 0x100, input, 1, 1, 0x3e000000u);
    msg[2] = 1; // nonzero X descriptor must fail in audio_parse
    send_packet(dev1, 0, 0);
    volume_packet(6, id1, 7, 1, 0x100, input, 1, 0, 0); // missing 4-byte volume
    send_packet(dev1, 0, 0);
    volume_packet(6, id1, 8, 1, 0x100, input, 1, 1, 0); // unexpected payload on getter
    send_packet(dev1, 0, 0);
    volume_packet(4, id1, 1, 1, 0x100, input, 1, 1, 0x3e000000u); // X descriptor on non-auto set
    send_packet(dev1, 0, 0);
    volume_packet(4, id1, 2, 1, 0x100, input, 1, 0, 0); // X descriptor on non-auto get
    send_packet(dev1, 0, 0);

    // Volume persists across separate IAudioDevice sessions (as Pikmin 3 opens one per call).
    uint32_t m2 = manager(sm);
    packet(6, 0, 4, 4, 0);
    call(m2, 0);
    uint32_t dev2 = tls[3];
    volume_packet(6, 0, 8, 1, 0x100, input, 3, 0, 0);
    assert(call(dev2, 0) == 0x3f000000u);

    // Non-auto cmd 1 updates volume and reads back via cmd 8 and cmd 2.
    volume_packet(4, 0, 1, 0, 0x100, input, 1, 1, 0x3e800000u); // 0.25f
    call(dev2, 0);
    volume_packet(6, id1, 8, 1, 0x100, input, 1, 0, 0);
    assert(call(dev1, id1) == 0x3e800000u);
    volume_packet(4, id1, 2, 0, 0x100, input, 0, 0, 0);
    assert(call(dev1, id1) == 0x3e800000u);

    close_session(&h, sm_session(&h, dev2));
    close_session(&h, sm_session(&h, m2));
    if (!domain) close_session(&h, sm_session(&h, dev1));
    close_session(&h, sm_session(&h, m1));
    h.audio_volume_set = 0;
    h.audio_volume_bits = 0;
}

static void lifecycle(uint32_t sm, unsigned domain) {
    uint32_t m = manager(sm), t;
    packet(5, 0, 3, 0, 0);
    assert(!call(m, 0));
    if (domain) {
        packet(5, 0, 0, 0, 0);
        assert(call(m, 0) == 1);
    }
    packet(4, domain, 1, 13, 0);
    assert(call(m, domain) == WORK && !tls[domain ? 13 : 9]);
    msg[domain ? 24 : 20] = 0x37564552;
    assert(call(m, domain) == 0x61b000);
    msg[domain ? 24 : 20] = 0;
    send_packet(m, 0, 0);
    msg[1] = 63;
    send_packet(m, 0, 0);

    assert(!create_transfer(&h, ARM32_HEAP_START, PIN, 0, &t));
    packet(4, domain, 0, 18, t);
    msg[6] = 0;
    send_packet(m, 0, 0);
    msg[6] = 0xffff8001;
    msg[5] = sm;
    send_packet(m, 0, 0);
    msg[5] = t;
    unsigned size = domain ? 30 : 26;
    msg[size] = WORK - A32_PAGE;
    send_packet(m, 0, 0);
    msg[size] = PIN + A32_PAGE;
    send_packet(m, 0, 0);
    assert(h.transfer[0].refs == 1);
    msg[size] = WORK;
    uint32_t id = call(m, domain);
    uint32_t r = domain ? m : tls[3];
    assert(domain ? (id == 2 && tls[4] == 1) : (!id && tls[2] == 32));
    assert(h.transfer[0].refs == 2);
    if (domain) {
        packet(5, 0, 2, 0, 0);
        call(m, 0);
        r = tls[3];
        assert(sm_session(&h, r)->audio == sm_session(&h, m)->audio);
    } else {
        assert(!close_object(&h, t) && close_object(&h, t) == BAD_HANDLE);
    }
    close_session(&h, sm_session(&h, m));
    assert(!a32_mem_access(&h.memory, ARM32_HEAP_START, PIN, 1));
    packet(4, id, 0, 0, 0);
    assert(call(r, id) == 48000);
    packet(4, id, 7, 0, 0);
    call(r, id);
    uint32_t event = tls[3];
    GuestEvent *e = event_for(&h, event);
    assert(tls[2] == 2 && e && !e->writer && !e->next_tick);
    packet(4, id, 5, 0, 0);
    call(r, id);
    uint64_t tick = e->next_tick;
    assert(tick);
    refresh_tick(e, tick);
    assert(e->signaled && e->next_tick == tick + 5000000);
    packet(4, id, 6, 0, 0);
    call(r, id);
    assert(!e->next_tick);

    // Legacy and auto-select update descriptors must never enter the native mixer.
    memset(msg, 0, sizeof msg);
    msg[0] = domain ? 0x02110004 : 0x02100004;
    msg[1] = domain ? (4 << 10) | 13 : 8;
    unsigned a = domain ? 4 : 2;
    msg[a] = msg[a+3] = 64;
    msg[a+1] = input;
    msg[a+4] = output;
    if (domain) { msg[16] = 0x100001; msg[17] = id; }
    unsigned cm = domain ? 20 : 12;
    msg[cm] = 0x49434653;
    msg[cm+2] = domain ? 10 : 4;
    h.window[output] = 0xa5;
    send_packet(r, 0, 0);
    msg[a+4] = active->tls;
    send_packet(r, 0, 0);
    assert(h.window[output] == 0xa5);
    memset(msg, 0, sizeof msg);
    if (domain) {
        msg[0] = 4; msg[1] = 8; msg[4] = 2; msg[5] = id;
        send_packet(r, 1, 0);
        send_packet(r, 0, 0);
        assert(h.transfer[0].refs == 1 && !close_object(&h, t));
    } else {
        msg[0] = 2;
        send_packet(r, 1, 0xf601);
    }
    assert(!e->renderer && !e->next_tick && !close_object(&h, event));
    assert(!h.transfer[0].refs && a32_mem_access(&h.memory, ARM32_HEAP_START, PIN, 1));
    close_session(&h, sm_session(&h, r));
}

static void update_packet(unsigned type, unsigned id, unsigned cmd, int automatic,
                          uint32_t in_len, uint32_t in_addr, uint32_t out_len, uint32_t out_addr) {
    memset(msg, 0, sizeof msg);
    msg[0] = type | (automatic ? 0x02110000u : 0x02100000u); // optional X[0], A[0], B[0..1]
    msg[1] = (automatic ? (4u << 10) : 0u) + 8u + (automatic ? 1u : 0u) + (id ? 4u : 0u);
    unsigned a = automatic ? 4u : 2u;
    msg[a] = in_len;
    msg[a + 1] = in_addr;
    msg[a + 2] = 0;
    msg[a + 3] = out_len;
    msg[a + 4] = out_addr;
    msg[a + 5] = 0;
    msg[a + 6] = 0;
    msg[a + 7] = 0;
    msg[a + 8] = 0;
    unsigned at = automatic ? 16u : 12u; // byte 52 -> 64 (word 16) with X, byte 44 -> 48 (word 12) without X
    if (id) {
        msg[at] = (16u << 16) | 1u;
        msg[at + 1] = id;
        at += 4u;
    }
    msg[at] = 0x49434653u;
    msg[at + 2] = cmd;
}

static void renderer_update(uint32_t sm, unsigned domain, uint32_t rev) {
    uint32_t m = manager(sm), t;
    if (domain) {
        packet(5, 0, 0, 0, 0);
        assert(call(m, 0) == 1);
    }
    // Open renderer with compact parameters matching our synthetic update packet.
    uint32_t params[18] = {48000, 240, 24, 0, 2, 1, 1, 0, 0, 0, 0, 0, rev, 0, 0};
    size_t need = ar_work_budget((const uint8_t *)params, rev);
    assert(need && need <= PIN);
    params[14] = (uint32_t)need;
    assert(!create_transfer(&h, ARM32_HEAP_START, PIN, 0, &t));
    packet(6, domain, 0, 18, t);
    unsigned at = 8 + (domain ? 4 : 0);
    memcpy(msg + at + 4, params, sizeof params);
    uint32_t id = call(m, domain);
    uint32_t r = domain ? m : tls[3];
    if (!domain) close_session(&h, sm_session(&h, m));

    unsigned rev_num = (rev >> 24) - 0x30u;
    unsigned render_info = rev_num >= 5 ? 0x10u : 0u;
    uint32_t mix_bytes = rev_num >= 7 ? (0x20u + 0x930u) : 0x930u;
    uint32_t in_total = 0x40 + 0x10 + 2 * 0x20 + 2 * 0x70 + 2 * 0x170 + 0xc0 + mix_bytes + 0x140 + 0x10;
    uint32_t out_total = 0x40 + 2 * 0x10 + 2 * 0x10 + 0x10 + 0x20 + 0x10 + 0xb0 + render_info;
    assert(in_total <= 4096);

    uint8_t *ib = h.window + input;
    uint8_t *ob = h.window + output;
    memset(ib, 0, in_total);
    audio_wr32(ib + 0x00, rev);
    audio_wr32(ib + 0x04, 0x10);
    audio_wr32(ib + 0x08, 2 * 0x20);
    audio_wr32(ib + 0x0c, 2 * 0x170);
    audio_wr32(ib + 0x10, 2 * 0x70);
    audio_wr32(ib + 0x14, 0xc0);
    audio_wr32(ib + 0x18, mix_bytes);
    audio_wr32(ib + 0x1c, 0x140);
    audio_wr32(ib + 0x20, 0x10);
    audio_wr32(ib + 0x3c, in_total);

    size_t o_pool = 0x40 + 0x10;
    size_t o_voice = o_pool + 2 * 0x20 + 2 * 0x70;
    // Pool 0: RequestAttach (4 -> 5), Pool 1: RequestDetach (2 -> 3).
    audio_wr32(ib + o_pool + 0x10, 4);
    audio_wr32(ib + o_pool + 0x20 + 0x10, 2);

    // Voice 0: started, non-looping 1000-sample buffer; Voice 1: started, looping 500-sample buffer.
    uint8_t *v0 = ib + o_voice;
    uint8_t *v1 = ib + o_voice + 0x170;
    v0[8] = 1; v0[9] = 1; v0[0x0a] = 0; v0[0x0b] = 2;
    audio_wr32(v0 + 0x0c, 48000);
    float one = 1.0f;
    memcpy(v0 + 0x1c, &one, 4);
    audio_wr64(v0 + 0x60, input);
    audio_wr64(v0 + 0x68, 2000);
    audio_wr32(v0 + 0x70, 0);
    audio_wr32(v0 + 0x74, 1000);
    v0[0x78] = 0; // non-looping

    v1[8] = 1; v1[9] = 1; v1[0x0a] = 0; v1[0x0b] = 2;
    audio_wr32(v1 + 0x0c, 48000);
    memcpy(v1 + 0x1c, &one, 4);
    audio_wr64(v1 + 0x60, input);
    audio_wr64(v1 + 0x68, 1000);
    audio_wr32(v1 + 0x70, 0);
    audio_wr32(v1 + 0x74, 500);
    v1[0x78] = 1; // looping

    unsigned cmd = domain ? 10u : 4u;
    int automatic = domain ? 1 : 0;
    unsigned type = domain ? 4u : 6u;

    // REV9+ must fail closed without touching guest output.
    if (rev_num > 8) {
        memset(ob, 0xa5, out_total);
        update_packet(type, id, cmd, automatic, in_total, input, out_total, output);
        send_packet(r, 0, 0);
        assert(ob[0] == 0xa5);
        close_session(&h, sm_session(&h, r));
        assert(!close_object(&h, t));
        return;
    }

    // Fail-closed malformed checks before any valid update.
    memset(ob, 0xa5, out_total + 16);
    // 1. Mismatched header revision.
    audio_wr32(ib, rev + 0x01000000u);
    update_packet(type, id, cmd, automatic, in_total, input, out_total, output);
    send_packet(r, 0, 0);
    audio_wr32(ib, rev);
    // 2. Wrong out_len (too small and too large).
    update_packet(type, id, cmd, automatic, in_total, input, out_total - 0x10, output);
    send_packet(r, 0, 0);
    update_packet(type, id, cmd, automatic, in_total, input, out_total + 0x10, output);
    send_packet(r, 0, 0);
    // 3. Overlapping in/out buffers.
    update_packet(type, id, cmd, automatic, in_total, input, out_total, input + 0x40);
    send_packet(r, 0, 0);
    // 4. Non-multiple section size.
    audio_wr32(ib + 0x08, 2 * 0x20 + 4);
    audio_wr32(ib + 0x3c, in_total + 4);
    update_packet(type, id, cmd, automatic, in_total + 4, input, out_total, output);
    send_packet(r, 0, 0);
    audio_wr32(ib + 0x08, 2 * 0x20);
    audio_wr32(ib + 0x3c, in_total);
    // 5. Legacy cmd=4 with X/C descriptors must be rejected.
    update_packet(4, id, 4, 1, in_total, input, out_total, output);
    send_packet(r, 0, 0);
    assert(ob[0] == 0xa5);

    // First valid update (renderer stopped): pools transition, voices enqueue without advancing.
    expect_write_len = out_total;
    update_packet(type, id, cmd, automatic, in_total, input, out_total, output);
    call(r, id);
    assert(rd(ob + 0x00) == rev && rd(ob + 0x04) == 0xb0u && rd(ob + 0x08) == 2 * 0x10u);
    assert(rd(ob + 0x0c) == 2 * 0x10u && rd(ob + 0x14) == 0x10u && rd(ob + 0x1c) == 0x20u);
    assert(rd(ob + 0x20) == 0x10u && rd(ob + 0x28) == render_info && rd(ob + 0x3c) == out_total);
    assert(rd(ob + 0x40) == 5 && rd(ob + 0x50) == 3);
    assert(read_u64(ob + 0x60) == 0 && rd(ob + 0x68) == 0);
    assert(read_u64(ob + 0x70) == 0 && rd(ob + 0x78) == 0);
    assert(ob[out_total] == 0xa5); // no overrun

    // Start renderer and simulate 10 elapsed audio frames (50 ms = 2400 samples at 48 kHz).
    packet(4, id, 5, 0, 0);
    call(r, id);
    AudioObject *robj = &sm_session(&h, r)->audio->objects[domain ? 1 : 0];
    assert(robj->kind == AUDIO_RENDERER && robj->started && robj->last_frame_ns);
    robj->last_frame_ns -= 10ull * AUDIO_FRAME_NS;
    v0[8] = 0; v0[0x7a] = 1; // already sent
    v1[8] = 0; v1[0x7a] = 1;
    update_packet(type, id, cmd, automatic, in_total, input, out_total, output);
    call(r, id);
    // Voice 0 (non-looping 1000 samples) finished and released 1 buffer.
    assert(read_u64(ob + 0x60) == 1000 && rd(ob + 0x68) == 1);
    // Voice 1 (looping 500 samples) played all 2400 samples and kept its buffer.
    assert(read_u64(ob + 0x70) == 2400 && rd(ob + 0x78) == 0);
    if (render_info) assert(read_u64(ob + out_total - 0x10) == 10);

    // Stopping voice 1 releases its active buffer and resets played samples.
    // On REV7+, also verify steady-state 0-dirty-mix update (mixes == 0x20).
    v1[0x0a] = 1;
    uint32_t stop_in = in_total;
    if (rev_num >= 7) {
        audio_wr32(ib + 0x18, 0x20);
        stop_in = in_total - 0x930u;
        audio_wr32(ib + 0x3c, stop_in);
    }
    update_packet(type, id, cmd, automatic, stop_in, input, out_total, output);
    call(r, id);
    assert(read_u64(ob + 0x70) == 0 && rd(ob + 0x78) == 1);

    expect_write_len = 256;
    close_session(&h, sm_session(&h, r));
    assert(!close_object(&h, t));
}

// The mixer: a PCM16 voice through the final mix to the device sink, its counts from what was rendered;
// a wave buffer outside readable memory released unplayed; a queued buffer dropped by a heap shrink
// before its pages go away; the render thread rendering while started and joined at close.
static void renderer_mix(uint32_t sm) {
    const uint32_t rev = 0x37564552; // REV7, as on Thor: a dirty-only mix section
    const uint32_t wave = ARM32_HEAP_START + PIN + 0x10000, far = ARM32_HEAP_START + (24u << 20);
    const uint32_t unmapped = ARM32_HEAP_START + (40u << 20);
    uint32_t m = manager(sm), t;
    uint32_t params[18] = {48000, 240, 24, 0, 3, 1, 1, 0, 0, 0, 0, 0, rev, 0, 0};
    size_t need = ar_work_budget((const uint8_t *)params, rev);
    assert(need && need <= PIN);
    params[14] = (uint32_t)need;
    assert(!create_transfer(&h, ARM32_HEAP_START, PIN, 0, &t));
    packet(6, 0, 0, 18, t);
    memcpy(msg + 12, params, sizeof params);
    call(m, 0);
    uint32_t r = tls[3];
    close_session(&h, sm_session(&h, m));
    AudioObject *robj = &sm_session(&h, r)->audio->objects[0];
    AudioMixer *mx = robj->mixer;
    assert(robj->kind == AUDIO_RENDERER && mx && mx->core.nv == 3 && mx->core.rate == 48000 && mx->core.samples == 240);

    int16_t *pcm16 = (int16_t *)(h.window + wave);
    for (unsigned i = 0; i < 1000; ++i) pcm16[i] = 16384; // 0.5
    pcm16 = (int16_t *)(h.window + far);
    for (unsigned i = 0; i < 4800; ++i) pcm16[i] = (int16_t)(i * 7);

    const uint32_t mixes = 0x20 + 0x930;
    const uint32_t in_total = 0x40 + 0x10 + 0x70 + 3 * 0x170 + mixes + 0x140 + 0x10;
    const uint32_t out_total = 0x40 + 3 * 0x10 + 0x20 + 0x10 + 0xb0 + 0x10;
    assert(in_total <= 4096);
    uint8_t *ib = h.window + input, *ob = h.window + output;
    memset(ib, 0, in_total);
    uint32_t hd[16] = {rev, 0x10, 0, 3 * 0x170, 0x70, 0, mixes, 0x140, 0x10, 0, 0, 0, 0, 0, 0, in_total};
    for (unsigned i = 0; i < 16; ++i) audio_wr32(ib + 4 * i, hd[i]);
    uint8_t *res = ib + 0x50, *v = res + 0x70, *mix = v + 3 * 0x170 + 0x20, *sink = mix + 0x930;
    float one = 1.0f, zero = 0.0f;
    memcpy(res + 4, &one, 4);  // resource 0: destination buffers 0 and 1 at 1.0
    memcpy(res + 8, &one, 4);
    res[0x64] = 1;
    for (unsigned k = 0; k < 3; ++k) {
        uint8_t *vk = v + 0x170 * k;
        vk[8] = 1; vk[9] = 1; vk[0x0b] = 2; // new, in use, started, PCM16
        audio_wr32(vk + 0x0c, 48000);
        audio_wr32(vk + 0x18, 1);
        memcpy(vk + 0x1c, &one, 4);
        memcpy(vk + 0x20, k == 2 ? &zero : &one, 4); // voice 2 is decoded but silent
        audio_wr32(vk + 0x58, 0);                    // into the final mix
    }
    audio_wr64(v + 0x60, wave);              // voice 0: 1000 samples, once
    audio_wr64(v + 0x68, 2000);
    audio_wr32(v + 0x74, 1000);
    audio_wr64(v + 0x170 + 0x60, unmapped);  // voice 1: memory the guest does not have
    audio_wr64(v + 0x170 + 0x68, 2000);
    audio_wr32(v + 0x170 + 0x74, 1000);
    audio_wr64(v + 0x2e0 + 0x60, far);       // voice 2: 4800 samples, looping, above 16 MiB
    audio_wr64(v + 0x2e0 + 0x68, 9600);
    audio_wr32(v + 0x2e0 + 0x74, 4800);
    v[0x2e0 + 0x78] = 1;
    memcpy(mix, &one, 4);                    // the final mix: 2 buffers, in use, id 0, no destination
    audio_wr32(mix + 8, 2);
    mix[0x0c] = 1;
    audio_wr32(mix + 0x924, 0x7fffffff);
    sink[0] = 1; sink[1] = 1;                // the device sink: final mix buffers 0, 1
    audio_wr32(sink + 0x120, 2);
    sink[0x124] = 0; sink[0x125] = 1;

    expect_write_len = out_total;
    update_packet(6, 0, 4, 0, in_total, input, out_total, output);
    call(r, 0);
    uint8_t *vo = ob + 0x40;
    assert(read_u64(vo) == 0 && rd(vo + 8) == 0);
    assert(read_u64(vo + 0x10) == 0 && rd(vo + 0x18) == 1); // released unplayed
    assert(read_u64(vo + 0x20) == 0 && rd(vo + 0x28) == 0);
    assert(mx->unreadable == 1 && mx->core.nmix == 1 && mx->core.sink_n == 2);

    // Five frames by hand while the renderer is stopped (its thread idles): 1200 samples.
    int16_t out[AM_FRAME_MAX * 2];
    pthread_mutex_lock(&mx->mu);
    for (unsigned f = 0; f < 5; ++f) {
        assert(am_render(&mx->core, out) == 240);
        if (!f) assert(out[0] == 16384 && out[1] == 16384 && out[2 * 239] == 16384 && out[2 * 239 + 1] == 16384);
    }
    assert(out[2 * 39] == 16384 && !out[2 * 40] && !out[2 * 239 + 1]); // voice 0 ended at sample 1000
    pthread_mutex_unlock(&mx->mu);
    for (unsigned k = 0; k < 3; ++k) {
        v[0x170 * k + 8] = 0;
        v[0x170 * k + 0x60 + 0x1a] = 1; // sent
    }
    update_packet(6, 0, 4, 0, in_total, input, out_total, output);
    call(r, 0);
    assert(read_u64(vo) == 1000 && rd(vo + 8) == 1);
    assert(rd(vo + 0x18) == 1);
    assert(read_u64(vo + 0x20) == 1200 && rd(vo + 0x28) == 0);

    // The heap shrinks below voice 2's queued buffer: it is released, and never read again.
    any_overlap_query = 1;
    uint32_t heap[4] = {0, 16u << 20};
    assert(!memory_service(&h, 1, heap) && !a32_mem_access(&h.memory, far, 9600, 0));
    pthread_mutex_lock(&mx->mu);
    assert(am_render(&mx->core, out) == 240);
    pthread_mutex_unlock(&mx->mu);
    update_packet(6, 0, 4, 0, in_total, input, out_total, output);
    call(r, 0);
    assert(read_u64(vo + 0x20) == 1200 && rd(vo + 0x28) == 1);
    heap[1] = 32u << 20;
    assert(!memory_service(&h, 1, heap));
    any_overlap_query = 0;

    // Started, the render thread renders and queues blocks on the output; closing joins it.
    packet(4, 0, 5, 0, 0);
    call(r, 0);
    assert(atomic_load(&mx->started));
    pthread_mutex_unlock(&h.lock); // the thread never takes it; the test does not need it while waiting
    for (unsigned i = 0; i < 400 && atomic_load(&pcm_appended) < 3; ++i) {
        struct timespec ts = {0, 5000000};
        nanosleep(&ts, NULL);
    }
    pthread_mutex_lock(&h.lock);
    assert(atomic_load(&pcm_appended) >= 3 && atomic_load(&mx->frames) >= 3);
    packet(4, 0, 6, 0, 0);
    call(r, 0);
    assert(!atomic_load(&mx->started));

    expect_write_len = 256;
    close_session(&h, sm_session(&h, r));
    assert(!close_object(&h, t));
    assert(pcm_opened == 1 && pcm_closed == 1);
}

// One request with optional PID, copied handle, one A and one B descriptor, and raw words.
// ipc_auto: the Auto form, with an empty X beside the A and an empty C beside the B.
static int ipc_auto;
static void ipc(unsigned cmd, int pid, uint32_t copy, uint32_t a_len, uint32_t a_addr,
                uint32_t b_len, uint32_t b_addr, const uint32_t *raw, unsigned nraw) {
    int na = a_len != 0, nb = b_len != 0;
    memset(msg, 0, sizeof msg);
    int nx = ipc_auto && na, nc = ipc_auto && nb;
    msg[0] = 4u | ((uint32_t)nx << 16) | ((uint32_t)na << 20) | ((uint32_t)nb << 24);
    msg[1] = (8u + nraw + (unsigned)nc) | (nc ? 3u << 10 : 0u); // the C's u16 size word, zero
    unsigned at = 2;
    if (pid || copy) {
        msg[1] |= 0x80000000u;
        msg[2] = (pid ? 1u : 0u) | (copy ? 2u : 0u);
        at = pid ? 5 : 3;
        if (copy) msg[at++] = copy;
    }
    at += 2 * (unsigned)nx; // the X descriptor: size 0, address 0
    if (na) { msg[at] = a_len; msg[at + 1] = a_addr; at += 3; }
    if (nb) { msg[at] = b_len; msg[at + 1] = b_addr; at += 3; }
    at = (at + 3) & ~3u;
    msg[at] = 0x49434653;
    msg[at + 2] = cmd;
    if (nraw) memcpy(msg + at + 4, raw, nraw * 4);
}

// audout:u: list and open, a refused rate, buffers copied at append and released once played,
// refused buffers answered with an error, and the host output closed with the stream.
static void audout(uint32_t sm) {
    packet(4, 0, 1, 2, 0);
    memcpy(msg + 8, "audout:u", 8);
    call(sm, 0);
    uint32_t m = tls[3];
    assert(tls[2] == 32 && m);
    int opened = pcm_opened, closed = pcm_closed, started = pcm_started;

    ipc(0, 0, 0, 0, 0, 0x100, output, NULL, 0);
    assert(call(m, 0) == 1 && !strcmp((const char *)h.window + output, "DeviceOut"));

    uint32_t p44[4] = {44100, 2, 0, 0};
    ipc_auto = 1;
    ipc(2, 0, 0, 0, 0, 0x100, output, NULL, 0);
    assert(call(m, 0) == 1);
    ipc(3, 1, 0xffff8001, 0x100, input, 0x100, output, p44, 4);
    send_packet(m, 1, AOUT_RATE_UNSUPPORTED);
    ipc_auto = 0;
    ipc(1, 1, 0xffff8001, 0x100, input, 0x100, output, p44, 4);
    send_packet(m, 1, AOUT_RATE_UNSUPPORTED);
    uint32_t p6[4] = {48000, 3, 0, 0};
    ipc(1, 1, 0xffff8001, 0x100, input, 0x100, output, p6, 4);
    send_packet(m, 1, AOUT_CHANNELS_UNSUPPORTED);
    assert(pcm_opened == opened);

    uint32_t p48[4] = {48000, 2, 0, 0};
    memset(h.window + input, 0, 0x100);
    ipc(1, 1, 0xffff8001, 0x100, input, 0x100, output, p48, 4);
    assert(call(m, 0) == 48000 && tls[9] == 2 && tls[10] == 2 && tls[11] == 1);
    uint32_t st = tls[3];
    close_session(&h, sm_session(&h, m));
    AudioObject *obj = &sm_session(&h, st)->audio->objects[0];
    AudioOutStream *s = obj->stream;
    assert(obj->kind == AUDIO_OUT && s && s->channels == 2 && pcm_opened == opened + 1);

    ipc(4, 0, 0, 0, 0, 0, 0, NULL, 0);
    call(st, 0);
    GuestEvent *event = event_for(&h, tls[3]);
    assert(event && event->renderer == obj && !event->next_tick);
    ipc(1, 0, 0, 0, 0, 0, 0, NULL, 0);
    call(st, 0);
    assert(s->started && pcm_started == started + 1 && event->next_tick);
    ipc(0, 0, 0, 0, 0, 0, 0, NULL, 0);
    assert(call(st, 0) == 0);

    // A buffer: 0x800 bytes at offset 0x100 of a 0x1000-byte allocation, tag 0x100001234.
    const uint32_t pcm = ARM32_HEAP_START + PIN + 0x20000;
    for (unsigned i = 0; i < 0x1000; ++i) h.window[pcm + i] = (uint8_t)(i * 3);
    uint8_t *info = h.window + input;
    memset(info, 0, AOUT_BUFFER_INFO);
    audio_wr64(info + 8, pcm);
    audio_wr64(info + 16, 0x1000);
    audio_wr64(info + 24, 0x800);
    audio_wr64(info + 32, 0x100);
    pcm_hold = 1;
    uint32_t tag[2] = {0x1234, 1};
    ipc_auto = 1; // AppendAudioOutBufferAuto, as Pikmin 3 Deluxe sends it
    ipc(7, 0, 0, AOUT_BUFFER_INFO, input, 0, 0, tag, 2);
    call(st, 0);
    ipc_auto = 0;
    assert(s->queued == 1 && pcm_nheld == 1 && pcm_held[0]->size == 0x800);
    assert(!memcmp(pcm_held[0]->ptr, h.window + pcm + 0x100, 0x800));
    h.window[pcm + 0x100] ^= 0xff; // the output plays its own copy
    assert(((uint8_t *)pcm_held[0]->ptr)[0] != h.window[pcm + 0x100]);

    ipc(6, 0, 0, 0, 0, 0, 0, tag, 2);
    assert(call(st, 0) == 1);
    expect_write_len = 8;
    ipc(5, 0, 0, 0, 0, 0x40, output, NULL, 0);
    assert(call(st, 0) == 0);
    pcm_play();
    ipc_auto = 1;
    ipc(8, 0, 0, 0, 0, 0x40, output, NULL, 0);
    assert(call(st, 0) == 1 && read_u64(h.window + output) == 0x100001234ull);
    ipc_auto = 0;
    ipc(6, 0, 0, 0, 0, 0, 0, tag, 2);
    assert(call(st, 0) == 0);
    ipc(10, 0, 0, 0, 0, 0, 0, NULL, 0);
    assert(call(st, 0) == 0x800 / 4 && !tls[9]);

    // Refused: memory the guest does not have, a size that is not whole frames, past the capacity.
    audio_wr64(info + 8, ARM32_HEAP_START + (40u << 20));
    audio_wr64(info + 32, 0);
    ipc(3, 0, 0, AOUT_BUFFER_INFO, input, 0, 0, tag, 2);
    send_packet(st, 1, AOUT_BAD_BUFFER);
    audio_wr64(info + 8, pcm);
    audio_wr64(info + 24, 0x7fe);
    ipc(3, 0, 0, AOUT_BUFFER_INFO, input, 0, 0, tag, 2);
    send_packet(st, 1, AOUT_BAD_BUFFER);
    audio_wr64(info + 24, 0x1004);   // more than the capacity
    ipc(3, 0, 0, AOUT_BUFFER_INFO, input, 0, 0, tag, 2);
    send_packet(st, 1, AOUT_BAD_BUFFER);
    assert(s->queued == 0 && pcm_nheld == 0);
    // An offset that does not fit the capacity is ignored (Pikmin 3 Deluxe's second movie sent
    // 0x1d000000 in a 0x18000-byte buffer and aborted at the refusal): played from the start
    audio_wr64(info + 24, 0x800);
    audio_wr64(info + 32, 0x1d000000);
    ipc(3, 0, 0, AOUT_BUFFER_INFO, input, 0, 0, tag, 2);
    assert(call(st, 0) == 0 && s->queued == 1 && pcm_nheld == 1 && pcm_held[0]->size == 0x800);
    assert(!memcmp(pcm_held[0]->ptr, h.window + pcm, 0x800));
    pcm_play();
    expect_write_len = 8;
    ipc(5, 0, 0, 0, 0, 0x40, output, NULL, 0);
    assert(call(st, 0) == 1 && read_u64(h.window + output) == 0x100001234ull);
    assert(s->queued == 0 && pcm_nheld == 0);

    // Volume, then a buffer still queued when the stream closes.
    float half = 0.5f;
    uint32_t bits;
    memcpy(&bits, &half, 4);
    ipc(12, 0, 0, 0, 0, 0, 0, &bits, 1);
    call(st, 0);
    ipc(13, 0, 0, 0, 0, 0, 0, NULL, 0);
    assert(call(st, 0) == bits);
    audio_wr64(info + 32, 0);
    ipc(3, 0, 0, AOUT_BUFFER_INFO, input, 0, 0, tag, 2);
    call(st, 0);
    ipc(9, 0, 0, 0, 0, 0, 0, NULL, 0);
    assert(call(st, 0) == 1 && pcm_nheld == 1);
    ipc(11, 0, 0, 0, 0, 0, 0, NULL, 0);
    assert(call(st, 0) == 0 && pcm_nheld == 1); // a flush while playing releases nothing
    ipc(2, 0, 0, 0, 0, 0, 0, NULL, 0);
    call(st, 0);
    assert(!s->started && !event->next_tick && !pcm_nheld);
    ipc(5, 0, 0, 0, 0, 0x40, output, NULL, 0);
    assert(call(st, 0) == 1 && read_u64(h.window + output) == 0x100001234ull && !s->queued);
    ipc(3, 0, 0, AOUT_BUFFER_INFO, input, 0, 0, tag, 2); // appended while stopped: a flush releases it
    call(st, 0);
    ipc(11, 0, 0, 0, 0, 0, 0, NULL, 0);
    assert(call(st, 0) == 1 && s->nreleased == 1 && !s->queued);
    ipc(5, 0, 0, 0, 0, 0x40, output, NULL, 0);
    assert(call(st, 0) == 1);
    ipc(1, 0, 0, 0, 0, 0, 0, NULL, 0);
    call(st, 0);
    ipc(3, 0, 0, AOUT_BUFFER_INFO, input, 0, 0, tag, 2);
    call(st, 0);
    assert(s->queued == 1 && pcm_nheld == 1);
    expect_write_len = 256;
    close_session(&h, sm_session(&h, st));
    assert(pcm_closed == closed + 1 && !event->renderer && !event->next_tick);
    pcm_hold = 0;
}

static void process_cache_svcs(void) {
    // Horizon AArch32 64From32 register order: {handle, size_lo, addr_lo, addr_hi, size_hi}.
    const uint32_t ids[3] = {0x5d, 0x5e, 0x5f};
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t r[5] = {0xffff8001u, 4096, input, 0, 0};
        assert(cache_service(&h, ids[i], r) == 0);

        // Zero-length flush on current process succeeds.
        uint32_t zero[5] = {0xffff8001u, 0, 0, 0, 0};
        assert(cache_service(&h, ids[i], zero) == 0);

        // Invalid process handles return BAD_HANDLE.
        uint32_t bad_h0[5] = {0, 64, input, 0, 0};
        assert(cache_service(&h, ids[i], bad_h0) == BAD_HANDLE);
        uint32_t bad_ht[5] = {0xffff8000u, 64, input, 0, 0};
        assert(cache_service(&h, ids[i], bad_ht) == BAD_HANDLE);

        // Nonzero high words, wraparound overflow, and unmapped ranges return 0xd401 (InvalidCurrentMemory).
        uint32_t hi_addr[5] = {0xffff8001u, 64, input, 1, 0};
        assert(cache_service(&h, ids[i], hi_addr) == 0xd401u);
        uint32_t hi_size[5] = {0xffff8001u, 64, input, 0, 1};
        assert(cache_service(&h, ids[i], hi_size) == 0xd401u);
        uint32_t wrap[5] = {0xffff8001u, 0x2000u, 0xfffff000u, 0, 0};
        assert(cache_service(&h, ids[i], wrap) == 0xd401u);
        uint32_t unmapped[5] = {0xffff8001u, 64, 0x1000u, 0, 0};
        assert(cache_service(&h, ids[i], unmapped) == 0xd401u);
    }

    // Pinned perm=0 transfer memory is PROT_NONE and must be rejected until closed.
    uint32_t t = 0;
    assert(!create_transfer(&h, ARM32_HEAP_START, PIN, 0, &t));
    uint32_t pinned[5] = {0xffff8001u, 4096, ARM32_HEAP_START, 0, 0};
    assert(cache_service(&h, 0x5f, pinned) == 0xd401u);
    assert(!close_object(&h, t));
    uint32_t restored[5] = {0xffff8001u, 4096, ARM32_HEAP_START, 0, 0};
    assert(cache_service(&h, 0x5f, restored) == 0);
}

// Rate matching (audout_rate.h): a speaker that plays exactly 48 kHz and a game that feeds
// 2,048-frame blocks, first 15 at once (as the Thor showed), then by its own clock for 200 s.
// Returns the underruns after the first second; *stretch the correction at the end.
static unsigned rate_sim(double feed, int off, double *stretch, double *level_ratio) {
    enum { BLOCK = 2048, CH = 2, FIFO = 64 };
    static int16_t in[BLOCK * CH], out[(BLOCK + 64) * CH];
    for (int i = 0; i < BLOCK * CH; ++i) in[i] = (int16_t)(i * 7);
    AoutRate r = {.off = (unsigned)off};
    double fin[FIFO] = {0}, fout[FIFO] = {0};
    unsigned head = 0, count = 0, underruns = 0;
    double t = 0, next_feed = 0, period = BLOCK / (48000.0 * feed);
    for (int k = 0; k < 15; ++k) {
        double q = 0; for (unsigned j = 0; j < count; ++j) q += fin[(head + j) % FIFO];
        aout_rate_update(&r, q);
        size_t m = aout_rate_process(&r, in, BLOCK, CH, out);
        fin[(head + count) % FIFO] = BLOCK; fout[(head + count) % FIFO] = (double)m; ++count;
    }
    const double tick = 0.004; // the device asks every 4 ms
    while (t < 200) {
        t += tick;
        double need = 48000 * tick;
        while (need > 0 && count) {
            double take = need < fout[head] ? need : fout[head];
            fout[head] -= take; need -= take;
            if (fout[head] <= 0) { head = (head + 1) % FIFO; --count; }
        }
        if (need > 0 && t > 1) ++underruns;
        while (next_feed <= t && count < FIFO) {
            next_feed += period;
            double q = 0; for (unsigned j = 0; j < count; ++j) q += fin[(head + j) % FIFO];
            aout_rate_update(&r, q);
            size_t m = aout_rate_process(&r, in, BLOCK, CH, out);
            assert(m <= aout_rate_max(BLOCK));
            fin[(head + count) % FIFO] = BLOCK; fout[(head + count) % FIFO] = (double)m; ++count;
        }
    }
    *stretch = r.stretch;
    *level_ratio = r.target > 0 ? r.level / r.target : 0;
    return underruns;
}

static void rate_matching(void) {
    // Unchanged until a correction is needed: the first blocks are copied as they are
    AoutRate r = {0};
    int16_t in[64 * 6], out[80 * 6];
    for (int i = 0; i < 64 * 6; ++i) in[i] = (int16_t)(i * 13 - 900);
    assert(aout_rate_process(&r, in, 64, 6, out) == 64 && !memcmp(in, out, sizeof in));
    // A ramp resampled 1 % slower stays a ramp across buffer edges: no step jumps
    r = (AoutRate){0};
    r.stretch = 0.01;
    int16_t ramp[256], got[300];
    int prev = -1;
    for (int b = 0; b < 4; ++b) {
        for (int i = 0; i < 256; ++i) ramp[i] = (int16_t)((b * 256 + i) * 10);
        size_t m = aout_rate_process(&r, ramp, 256, 1, got);
        assert(m >= 252 && m <= 262);
        for (size_t i = 0; i < m; ++i) {
            if (prev >= 0) assert(got[i] >= prev && got[i] - prev <= 10);
            prev = got[i];
        }
    }
    double stretch, level;
    // Without rate matching the 0.7 %-short feed runs dry; with it, never after the first second
    unsigned dry = rate_sim(0.993, 1, &stretch, &level);
    assert(dry > 100);
    unsigned wet = rate_sim(0.993, 0, &stretch, &level);
    fprintf(stderr, "rate matching, fed 0.7 %% short for 200 s: %u underruns off, %u on, %+.2f %% slower, level %.2f of target\n",
            dry, wet, stretch * 100, level);
    assert(wet == 0 && stretch > 0.004 && stretch <= 0.01 && level > 0.3);
    // A game that feeds at the true rate gets almost no correction
    assert(rate_sim(1.0, 0, &stretch, &level) == 0 && fabs(stretch) < 0.003);
    // Fed 0.5 % fast, it plays a little faster and the queue does not grow without bound
    assert(rate_sim(1.005, 0, &stretch, &level) == 0 && stretch < 0 && level < 2.0);
}

int main(void) {
    active = &h.main_thread;
    active->host = &h;
    active->tls = 0x10000;
    h.window = mmap(NULL, WINDOW, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(h.window != MAP_FAILED);
    tls = (uint32_t *)(h.window + active->tls);
    h.memory.window = h.window;
    h.memory.pool = 64 << 20;
    h.memory.host_page = getpagesize();
    uint32_t heap[4] = {0, 32 << 20}, sm;
    assert(!a32_mem_change(&h.memory, 1, heap));
    assert(!pthread_mutex_init(&h.lock, NULL) && !pthread_cond_init(&h.changed, NULL));
    pthread_mutex_lock(&h.lock);
    assert(!new_session(&h, SERVICE_MANAGER, NULL, &sm));
    sm_session(&h, sm)->registered = 1;
    // The silent, clock-counted voices; renderer_mix below mixes them.
    assert(!setenv("PN_A32_AUDIO", "0", 1));
    device_and_capacity(sm);
    device_events(sm, 0);
    device_events(sm, 1);
    device_volume(sm, 0);
    device_volume(sm, 1);
    lifecycle(sm, 0);
    lifecycle(sm, 1);
    renderer_update(sm, 0, 0x34564552); // REV4 plain
    renderer_update(sm, 1, 0x34564552); // REV4 domain
    renderer_update(sm, 0, 0x37564552); // REV7 plain (matches Thor)
    renderer_update(sm, 1, 0x37564552); // REV7 domain
    renderer_update(sm, 0, 0x39564552); // REV9+ fail-closed
    assert(!unsetenv("PN_A32_AUDIO"));
    renderer_mix(sm);
    audout(sm);
    rate_matching();
    // Worker-thread TransferMemory creation (perm=0) must succeed while workers are live.
    h.workers[0].state = STARTED;
    h.workers[0].thread.host = &h;
    active = &h.workers[0].thread;
    uint32_t wt = 0;
    assert(!create_transfer(&h, ARM32_HEAP_START, PIN, 0, &wt) && wt > OBJECT_BASE);
    assert(!close_object(&h, wt));
    assert(a32_mem_access(&h.memory, ARM32_HEAP_START, PIN, 1));
    active = &h.main_thread;
    h.workers[0] = (Worker){0};
    for (unsigned i = 0; i < SM_SLOTS; ++i) assert(!h.audio[i].refs);
    process_cache_svcs();
    close_session(&h, sm_session(&h, sm));
    pthread_mutex_unlock(&h.lock);
    pthread_mutex_destroy(&h.lock);
    pthread_cond_destroy(&h.changed);
    munmap(h.window, WINDOW);
    puts("PASS ARM32 audren plain/domain IPC, validation, events and transfer lifetime");
    puts("PASS ARM32 audren mixer: rendered PCM and counts, unreadable and shrunk-away buffers, render thread");
    puts("PASS ARM32 audout:u list/open (and Auto), copied buffers released when played or stopped, flush, refused buffers, close");
}
