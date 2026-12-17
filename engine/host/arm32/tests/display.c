// Standalone test only. Include the runtime to inject synthetic SDK entry
// points without exposing host test hooks to the Android build.
#include "../runtime.c"
#include "fixture.h"
#include <assert.h>

enum { MAIN = 0x400000, OUT = MAIN + 0x18100, CALL = MAIN + 0xe00 };
static const char *names[] = {
    "_ZN2nn2vi10InitializeEv",
    "_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE",
    "_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE",
    "_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE",
    "_ZN2nn2vi20GetDisplayVsyncEventEPNS_2os15SystemEventTypeEPNS0_7DisplayE",
    "_ZN2nn2vi19SetLayerScalingModeEPNS0_5LayerENS0_11ScalingModeE",
};
static int objects[3], initialized;
static void vi_init(void) { ++initialized; }
static uint32_t vi_open(void **p) { *p = objects; return 0; }
static uint32_t vi_next(void **p, void *obj) {
    assert(obj == objects || obj == objects + 1);
    *p = (int *)obj + 1;
    return 0;
}
static uint32_t vi_scale(void *layer, int mode) {
    assert(layer == objects + 1 && mode == 2);
    return 17;
}
void *a32_find_host(const char *name) {
    void *fn[] = {(void *)vi_init, (void *)vi_open, (void *)vi_next, (void *)vi_next, (void *)abort, (void *)vi_scale};
    for (unsigned i = 0; i < 6; ++i) if (!strcmp(name, names[i])) return fn[i];
    return NULL;
}
uint64_t a32_system_tick(void) { return 1; }
uint64_t a32_entropy64(void) { return 2; }
void a32_guest_write_prepare(void *addr, size_t len) { (void)addr; (void)len; }
void a32_thread_fault_init(void) {}

static uint32_t invoke(NxArm32 *h, uint32_t pc, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    uint32_t args[] = {a,b,c,d}, result;
    const char *err = nxhost_arm32_call(h, pc, args, NULL, NULL, &result);
    if (err) fprintf(stderr, "%s\n", err);
    assert(!err);
    return result;
}

int main(void) {
    alarm(10);
    NxArm32 *h = NULL;
    assert(!nxhost_arm32_open("code/arm32.pack", &trusted, NX_A32_EXECUTE, &h));
    assert(!((uintptr_t)h->window & 0xffff));
    A32Set *set = calloc(1, sizeof *set + sizeof(Module));
    assert(set);
    set->count = 1;
    Module *m = set->modules;
    uint32_t data[320] = {0};
    m->data = (uint8_t *)data;
    m->tag[SYMTAB] = 64;
    m->tag[STRTAB] = 256;
    m->tag[JMPREL] = 768;
    m->tag[PLTRELSZ] = 6*8;
    for (unsigned i = 0; i < 6; ++i) {
        data[20+4*i] = 1+80*i;
        m->data[80+16*i+12] = 0x12;
        strcpy((char *)m->data + 257 + 80*i, names[i]);
        data[192+2*i] = 1024+4*i;
        data[193+2*i] = ((i+1)<<8) | 22;
    }
    assert(!a32_bind_forced(&h->bindings, set, a32_find_host) && h->bindings.count == 6);
    free(set);
    h->bindings.map = map_graphics;
    h->create_system_event = CALL + 0x20;
    h->event_writer = CALL + 0x50;
    uint32_t *vi = data + 256;
    uint32_t *out = (uint32_t *)(h->window + OUT);
    out[1] = 0xfeed1234;
    invoke(h, CALL, 0, 0, vi[0], 0);
    assert(initialized == 1 && !invoke(h, CALL, OUT, 0, vi[1], 0));
    assert(out[0] && out[1] == 0xfeed1234 && h->bindings.display == objects);
    assert(!invoke(h, CALL, OUT+4, out[0], vi[2], 0));
    assert(out[1] && out[1] != out[0] && h->bindings.layer == objects+1);
    assert(invoke(h, CALL, out[1], 2, vi[5], 0) == 17);
    assert(!invoke(h, CALL, OUT+8, out[1], vi[3], 0));
    assert(out[2] && out[2] != out[1] && h->bindings.native_window == objects+2);
    assert(!invoke(h, CALL, OUT+16, out[0], vi[4], 0));
    uint32_t writer = out[4], reader = out[5];
    GuestEvent *e = event_for(h, writer);
    assert(e && e->reader == reader && e->next_tick);
    assert(!invoke(h, CALL, OUT+16, out[0], vi[4], 0) && out[4] == writer);
    assert(h->object_serial == 2);
    e->next_tick = monotonic_ns() + VSYNC_NS;
    assert(invoke(h, MAIN+0x500, 1000000, OUT+20, 1, 0) == TIMED_OUT);
    uint64_t due = e->next_tick;
    assert(!invoke(h, MAIN+0x500, 250000000, OUT+20, 1, 0));
    assert(monotonic_ns() >= due && e->next_tick > due);
    assert(!invoke(h, MAIN+0xd50, reader, 0, 0, 0));
    assert(!invoke(h, MAIN+0x500, UINT32_MAX, OUT+20, 1, UINT32_MAX));
    assert(!invoke(h, MAIN+0xd50, reader, 0, 0, 0));
    // Closing only the writer handle keeps host-driven VSync ticks alive for the reader.
    assert(!invoke(h, MAIN+0x520, writer, 0, 0, 0));
    assert(e->next_tick && e->vsync_addr == OUT + 16);
    assert(!invoke(h, MAIN+0x500, 250000000, OUT+20, 1, 0));
    assert(!invoke(h, MAIN+0xd50, reader, 0, 0, 0));
    assert(!invoke(h, MAIN+0x520, reader, 0, 0, 0));
    assert(!e->next_tick && !e->vsync_addr);
    assert(!invoke(h, CALL, OUT+16, out[0], vi[4], 0) && out[4] != writer);
    uint32_t args[] = {OUT, out[1], vi[4], 0}, result;
    assert(nxhost_arm32_call(h, CALL, args, NULL, NULL, &result));
    assert(!strcmp(sm_target((const uint8_t *)"dispdrv"), "dispdrv"));
    assert(!strcmp(sm_target((const uint8_t *)"audout:u"), "audout:u"));
    assert(!strcmp(sm_target((const uint8_t *)"unknown!"), "unrecognized"));
    nxhost_arm32_close(h);
    puts("PASS VI imports, output width, nested SDK event, timeout, repeat wait, close, rebind, wrong handle and service labels");
}
