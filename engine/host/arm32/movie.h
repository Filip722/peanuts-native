// ARM32 movie::Decoder take-over (movie.c): the SDK movie library's video and audio decoder
// served on the host, as hle_movie.c does for 64-bit games. The SDK's own Decoder reaches
// NVIDIA's hardware path (NvMMLite → NvRm → NvOs), which the runtime never initialises.
#pragma once
#include <stddef.h>
#include <stdint.h>

// The decoder's methods, in the order of the bindings (gen_bridges.py MOVIE).
enum {
    A32_MOVIE_CTOR5, A32_MOVIE_CTOR4, A32_MOVIE_CTOR3, A32_MOVIE_DTOR, A32_MOVIE_DTOR_DELETE,
    A32_MOVIE_CONFIGURE, A32_MOVIE_REGISTER_EVENTS, A32_MOVIE_START, A32_MOVIE_STOP,
    A32_MOVIE_RESET, A32_MOVIE_FLUSH, A32_MOVIE_ACQUIRE_INPUT, A32_MOVIE_GET_INPUT,
    A32_MOVIE_SEND_INPUT, A32_MOVIE_ACQUIRE_OUTPUT, A32_MOVIE_OUTPUT_FORMAT,
    A32_MOVIE_OUTPUT_BUFFER_FORMAT, A32_MOVIE_OUTPUT_SIZE, A32_MOVIE_GET_OUTPUT,
    A32_MOVIE_GET_OUTPUT_FORMAT, A32_MOVIE_RELEASE_OUTPUT, A32_MOVIE_LAST_ERROR,
    A32_MOVIE_METHODS
};

// The guest SDK functions the decoder calls (as hle_movie.c's G), resolved at load.
enum {
    A32_MS_SET_DATA, A32_MS_SET_RANGE, A32_MS_DATA, A32_MS_CAPACITY, A32_MS_SIZE,
    A32_MS_SET_I32, A32_MS_SET_RECT, A32_MS_FIND_I32, A32_MS_FIND_BUFFER, A32_MS_SIGNAL,
    A32_MS_MALLOC, A32_MS_FREE, A32_MS_DELETE, A32_MS_VTABLE, A32_MS_SDK_DTOR1,
    A32_MS_SDK_DTOR0, A32_MS_SDK_DTOR2, A32_MS_COUNT
};

// The runtime side. Every address is a guest address; host pointers never enter guest memory.
typedef struct {
    void *ctx;
    // A host view of guest memory, or NULL when [addr, addr + len) is not mapped so.
    void *(*map)(void *ctx, uint32_t addr, uint32_t len, int write);
    // Called before the host writes guest memory (write-tracked pages).
    void (*write_prepare)(void *ctx, void *host, size_t len);
    // Bytes on the calling guest thread's stack for this call's arguments; 0 when out of room.
    uint32_t (*push)(void *ctx, const void *data, uint32_t len);
    // Run guest code at pc with up to 8 word arguments on the calling guest thread; 1 when it returned.
    int (*call)(void *ctx, uint32_t pc, const uint32_t *args, unsigned n, uint32_t *ret);
    // The guest address of a decoder method's binding (for the decoder's own vtable copy).
    uint32_t (*method_address)(void *ctx, unsigned method);
} A32MovieGuest;

// Load: the SDK functions by name (0 = missing). Returns 1 when the take-over can run; else the
// bindings are left unpatched and the SDK's decoder runs as before.
int a32_movie_resolve(uint32_t (*lookup)(void *ctx, const char *name, int function), void *ctx);
int a32_movie_available(void);
// A movie::Decoder export's method (ARM32 mangling), or -1 when the host does not serve it.
int a32_movie_method(const char *name);
// A served method's guest address (from the exports), so the vtable copy points it at the host.
void a32_movie_note(uint32_t guest, int method);
// One decoder method: r[0..3] in and r[0] out, sp the guest stack pointer (stack arguments).
void a32_movie_call(const A32MovieGuest *g, unsigned method, uint32_t *r, uint32_t sp);
