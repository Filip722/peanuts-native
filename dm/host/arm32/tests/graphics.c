// Synthetic ARM32 import table and guest window. Never pass a native
// function pointer back to the emulated program.
#include "bridges.h"
#define DM_ARM32_IMPL
#include "arm32.h"
#include "../../gfx/nvn/nvn_protos.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static _Alignas(16) uint8_t window[32768];
static unsigned inits, queries, resolved;
static void *map(uint32_t addr, uint32_t bytes, int write) {
    if (!addr || addr >= sizeof window || bytes > sizeof window - addr ||
        (write && addr < 1024)) return NULL;
    return window + addr;
}

static void init(void *address, unsigned long bytes) {
    assert(address == window + 4096 && bytes == 8192);
    ++inits;
}
static void integer(const NVNdevice *d, NVNdeviceInfo item, int *out) {
    assert(!d && (unsigned)item == 1 && out == (int *)(window + 1024));
    *out = 313;
    ++queries;
}
static void defaults(NVNdeviceBuilder *builder) {
    assert((void *)builder == window + 2048);
    builder->reserved[0] = 77;
}
static NVNboolean initialize(NVNdevice *device, const NVNdeviceBuilder *builder) {
    assert((void *)device == window + 4096 && builder->reserved[0] == 77);
    return 1;
}
static PFNNVNGENERICFUNCPTRPROC proc(const NVNdevice *d, const char *name) {
    assert(!d);
    ++resolved;
    if (!strcmp(name, "nvnDeviceGetInteger")) return (PFNNVNGENERICFUNCPTRPROC)integer;
    if (!strcmp(name, "nvnDeviceBuilderSetDefaults")) return (PFNNVNGENERICFUNCPTRPROC)defaults;
    if (!strcmp(name, "nvnDeviceInitialize")) return (PFNNVNGENERICFUNCPTRPROC)initialize;
    if (!strcmp(name, "nvnQueueInitialize")) return (PFNNVNGENERICFUNCPTRPROC)abort;
    return NULL;
}
static void *boot(const char *name) {
    assert(!strcmp(name, "nvnDeviceGetProcAddress"));
    return (void *)proc;
}
static void *lookup(const char *name) {
    if (!strcmp(name, "_ZN2nv18InitializeGraphicsEPvm")) return (void *)init;
    if (!strcmp(name, "nvnBootstrapLoader")) return (void *)boot;
    return NULL;
}
static uint32_t slot(uint32_t pc) {
    assert(pc >= ARM32_HLE_BASE && pc < ARM32_HLE_BASE + 4*ARM32_HLE_MAX_SLOTS && !(pc & 3));
    return (pc - ARM32_HLE_BASE)/4;
}
static uint32_t find(A32Bindings *b, uint32_t proc_slot, const char *name) {
    strcpy((char *)window + 64, name);
    uint32_t r[4] = {0,64,21,22};
    assert(a32_call_forced(b, proc_slot, r) == 1 && r[1] == 64 && r[2] == 21 && r[3] == 22);
    return r[0];
}

int main(void) {
    A32Set *set = calloc(1, sizeof *set + sizeof(Module));
    assert(set);
    set->count = 1;
    Module *m = set->modules;
    uint32_t image[256] = {0};
    m->data = (uint8_t *)image;
    m->nseg = 3;
    m->seg[1] = (Segment){.va = 600, .bytes = 48};
    strcpy((char *)m->data + 600, "NintendoSDK_nnSdk-8_2_0");
    m->tag[SYMTAB] = 64;
    m->tag[STRTAB] = 256;
    m->tag[JMPREL] = 512;
    m->tag[PLTRELSZ] = 4*8;
    strcpy((char *)m->data + 257, "_ZN2nv18InitializeGraphicsEPvj");
    strcpy((char *)m->data + 320, "nvnBootstrapLoader");
    for (unsigned i=0; i<4; ++i) {
        image[20+i*4] = i ? 64 : 1;
        m->data[80+16*i+12] = i < 2 ? 0x12 : 0x10;
        image[128+2*i] = 768+4*i;
        image[129+2*i] = ((i+1)<<8) | (i == 3 ? 21 : 22);
    }
    A32Bindings b, other = {0};
    assert(!a32_bind_forced(&b,set,lookup) && b.count == 2 && b.sdk_major == 8);
    b.map = map;
    assert(image[193] == image[194] && !image[195]);
    uint32_t setup = slot(image[192]), loader = slot(image[193]);
    uint32_t r[4] = {4096,8192,0,0};
    assert(a32_call_forced(&b,setup,r)==1 && inits==1 && r[0]==4096);
    r[1] = UINT32_MAX;
    assert(a32_call_forced(&b,setup,r)==-1 && inits==1);
    r[0] = sizeof window - 1;
    window[r[0]] = 'x';
    assert(a32_call_forced(&b,loader,r)==-1);
    r[0] = 128;
    strcpy((char *)window+128,"nvnDeviceGetProcAddress");
    assert(a32_call_forced(&b,loader,r)==1);
    uint32_t ps = slot(r[0]);
    assert(!find(&b,ps,"unknown") && !resolved);
    uint32_t query = slot(find(&b,ps,"nvnDeviceGetInteger"));
    assert(query == slot(find(&b,ps,"nvnDeviceGetInteger")) && resolved==1);
    r[0]=0; r[1]=1; r[2]=1024;
    assert(!a32_call_forced(&other,query,r));
    assert(a32_call_forced(&b,query,r)==1 && queries==1 && *(int *)(window+1024)==313);
    r[2]=64;
    assert(a32_call_forced(&b,query,r)==-1 && queries==1);
    uint32_t builder = slot(find(&b,ps,"nvnDeviceBuilderSetDefaults"));
    r[0]=2048;
    assert(a32_call_forced(&b,builder,r)==1);
    uint32_t device = slot(find(&b,ps,"nvnDeviceInitialize"));
    r[0]=4096; r[1]=2048;
    assert(a32_call_forced(&b,device,r)==1 && r[0]==1);
    uint32_t queue = slot(find(&b,ps,"nvnQueueInitialize"));
    assert(a32_call_forced(&b,queue,r)==-2);
    free(set);
    puts("PASS A32 graphics aliases, SDK, bounds, NVN slots, queries, device and unsupported calls");
}
