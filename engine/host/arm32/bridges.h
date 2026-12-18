#pragma once
#include "loader_internal.h"
#include "diagnostics.h"

enum { A32_FORCE_FIRST = 0x8000, A32_FORCE_LIMIT = 1024 };
enum { A32_NVN_FIRST = 0x9000, A32_NVN_LIMIT = 1024 };
enum {
    A32_VI_DISPLAY_TOKEN = 0xfffe0001u,
    A32_VI_LAYER_TOKEN = 0xfffe0002u,
    A32_VI_WINDOW_TOKEN = 0xfffe0003u
};
typedef void *(*A32GuestMap)(uint32_t addr, uint32_t size, int write);
typedef void (*A32GuestCallback)(uint32_t pc, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3);
typedef struct {
    uint32_t storage, bytes;
    uint8_t *host_base;
} A32PoolSpan;
typedef struct {
    void *nvn[A32_NVN_LIMIT];
    void *(*nvn_loader)(const char *);
    struct A32Device *devices;
    unsigned device_count;
    struct A32Pool *pools, *virtual_pools;
    struct A32Pool **pool_buckets;
    A32PoolSpan *reg_pools;
    unsigned reg_pool_count, reg_pool_cap;
    unsigned pool_count, pool_logs;
    uint64_t next_vgpu, obj_serial;
    struct A32Descriptor *descriptors;
    unsigned descriptor_count, descriptor_logs;
    struct A32Queue *queues;
    unsigned queue_count, queue_logs, submit_logs;
    struct A32Texture *textures;
    struct A32Texture **tex_addr_buckets, **tex_tok_buckets;
    unsigned texture_count, texture_logs;
    struct A32Window *windows;
    unsigned window_count, window_logs, present_logs;
    unsigned diag_presents;
    A32RecordStats diag;
    A32ListRecord *diag_lists;
    unsigned diag_generation;
    unsigned missing_nvn_logs, end_lr_count, submit_lr_logs;
    uint32_t end_lrs[8];
    struct A32Sync *syncs;
    unsigned sync_count, sync_logs;
    struct A32Buffer *buffers;
    struct A32Buffer **buf_addr_buckets, **buf_tok_buckets;
    unsigned buffer_count, buffer_logs;
    unsigned buf_tok_mask;   // graphics.c: buf_tok_buckets holds buf_tok_mask + 1 buckets, doubled as buffers grow (0: not made yet)
    unsigned buffer_sweep_at;   // graphics.c reclaim_dead_buffers: the count at which to sweep next (0: A32_BUF_SWEEP)
    struct A32Event *events;
    unsigned event_count;
    unsigned cascaded_tex, cascaded_buf, cascaded_ev, cascade_logs;
    unsigned finalized_tex, tex_copy_logs, tex_remat_logs;
    struct A32CmdBuf *cmds, *cmds_tail;
    struct A32CmdBuf **cmd_buckets;
    unsigned cmd_count, cmd_logs, cmd_reclaim_logs;
    struct A32CmdBuf *retired_cmds;
    unsigned retired_cmd_count;
    void *cmd_finish_fn;
    struct A32Program *programs;
    struct A32Program **program_buckets;
    unsigned program_count, program_logs;
    uint64_t *cmd_handles;
    unsigned cmd_handle_count, cmd_handle_cap;
    unsigned sampler_logs, registration_logs;
    void *display, *layer, *native_window;
    uint8_t *window;
    A32GuestMap map;
    A32GuestCallback callback;
    unsigned sdk_major;
    void *functions[A32_FORCE_LIMIT];
    uint8_t forced_logged[A32_FORCE_LIMIT];
    unsigned count;
} A32Bindings;

typedef void *(*A32Lookup)(const char *);
const char *a32_bind_forced(A32Bindings *bindings, A32Set *set, A32Lookup lookup);
// Special return codes that require releasing locks before invoking callbacks
// or potentially blocking host operations.
enum {
    A32_CALL_RETRY_WRLOCK = -4,
    A32_CALL_VSYNC = 2,
    A32_CALL_WAIT = 3,
    A32_CALL_HID_EVENT = 4,
    A32_CALL_OE_MSG_EV = 5,
    A32_CALL_SYS_EV_UNSIG = 6,
    A32_CALL_SYS_EV_SIG = 7
};
enum {
    A32_WAIT_NONE = 0,
    A32_WAIT_QUEUE_FINISH,
    A32_WAIT_QUEUE_SUBMIT,
    A32_WAIT_QUEUE_FLUSH,
    A32_WAIT_QUEUE_FENCE_SYNC,
    A32_WAIT_QUEUE_WAIT_SYNC,
    A32_WAIT_QUEUE_PRESENT,
    A32_WAIT_SYNC,
    A32_WAIT_WINDOW_ACQUIRE,
    A32_WAIT_QUEUE_ACQUIRE
};
typedef struct {
    int kind;
    unsigned diag_present;
    int read_only, retry_writer;
    uint64_t queue_ticket;
    void *fn;
    void *flush_fn;
    void *obj0, *obj1;
    uint32_t out_addr;
    int32_t count, flush_count;
    int32_t arg0, arg1;
    uint64_t timeout;
    uint64_t *heap_handles;
    uint64_t *flush_handles;
    uint64_t small_handles[8];
    _Alignas(16) uint8_t sync_snap[64];
} A32WaitOp;
int a32_slot_is_read_only_cmd(uint32_t slot);
// Spatial hash bucket of a 256-byte guest block (tests check its neighbour spread).
unsigned a32_hash_block(uint32_t block);
int a32_slot_is_read_only(uint32_t slot);
const char *a32_last_nvn_name(void);
const char *a32_forced_name(uint32_t slot);
// Return 1 on success, 0 for a missing slot, negative on invalid or unsupported calls.
int a32_call_nvn_wait(A32Bindings *bindings, uint32_t slot, uint32_t *regs, uint8_t *vfp, A32WaitOp *wait);
static inline int a32_call_nvn(A32Bindings *bindings, uint32_t slot, uint32_t *regs, uint8_t *vfp) {
    return a32_call_nvn_wait(bindings, slot, regs, vfp, NULL);
}
void a32_exec_wait(const A32WaitOp *wait, uint32_t *result, int32_t *out_idx);
int a32_complete_wait(A32Bindings *bindings, const A32WaitOp *wait, uint32_t *regs, uint32_t result, int32_t out_idx);
int a32_boot_nvn(A32Bindings *bindings, void *loader, uint32_t *regs);
int a32_call_forced_wait(A32Bindings *bindings, uint32_t slot, uint32_t *regs, uint8_t *vfp, A32WaitOp *wait);
static inline int a32_call_forced_vfp(A32Bindings *bindings, uint32_t slot, uint32_t *regs, uint8_t *vfp) {
    return a32_call_forced_wait(bindings, slot, regs, vfp, NULL);
}
static inline int a32_call_forced(A32Bindings *bindings, uint32_t slot, uint32_t *regs) {
    return a32_call_forced_wait(bindings, slot, regs, NULL, NULL);
}
int a32_pool_overlaps(const A32Bindings *b, uint32_t addr, uint32_t bytes);
void a32_drain_retired_cmds(A32Bindings *b);
void a32_close_pools(A32Bindings *b);
void *a32_find_host(const char *name);
void a32_guest_write_prepare(void *addr, size_t len);
void a32_thread_fault_init(void);
