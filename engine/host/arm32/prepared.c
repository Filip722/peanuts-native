// The private Java store selects the build. Neither argv nor the game folder
// can supply an expected digest. Like nxlaunch, this binding is single-use.
#include "launch.h"
#include "../hle.h"
#include "bridges.h"
#include "../map_limit.h"
#include <jni.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>

extern void hid_keys_init(void);
extern void crash_install(void);
extern void crash_thread_init(void);
extern void vka_a32_start_trace(void);

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static enum { EMPTY, READY, USED } state;
static char directory[PATH_MAX];
static NxArm32Pin selected;

JNIEXPORT jboolean JNICALL Java_dev_peanuts_app_Arm32Workflow_bind(
        JNIEnv *env, jclass type, jstring dir, jbyteArray pin) {
    (void)type;
    if (!dir || !pin || (*env)->GetArrayLength(env, pin) != 76) return JNI_FALSE;
    jbyte bytes[76];
    (*env)->GetByteArrayRegion(env, pin, 0, sizeof bytes, bytes);
    if ((*env)->ExceptionCheck(env)) return JNI_FALSE;
    const char *path = (*env)->GetStringUTFChars(env, dir, NULL);
    if (!path) return JNI_FALSE;
    pthread_mutex_lock(&lock);
    int ok = state == EMPTY && path[0] == '/' && strlen(path) < sizeof directory;
    if (ok) {
        strcpy(directory, path);
        // Android arm64-v8a is little endian. Do not copy struct padding.
        memcpy(&selected.title, bytes, 8);
        memcpy(&selected.version, bytes + 8, 4);
        memcpy(selected.revision, bytes + 12, 32);
        memcpy(selected.digest, bytes + 44, 32);
        state = READY;
    }
    pthread_mutex_unlock(&lock);
    (*env)->ReleaseStringUTFChars(env, dir, path);
    return ok ? JNI_TRUE : JNI_FALSE;
}

int a32_launch_prepared(int argc) {
    pthread_mutex_lock(&lock);
    int ready = state == READY && argc == 2;
    state = USED;
    pthread_mutex_unlock(&lock);
    if (!ready) return 2;
    // Match engine/host/main.c so placed Vulkan memory swaps and dirty-page write
    // tracking hooks (vka_mem.c, nvn_dirty.c) have an installed SIGSEGV handler.
    struct rlimit rl;
    if (!getrlimit(RLIMIT_NOFILE, &rl) && rl.rlim_cur < 4096) {
        rl.rlim_cur = rl.rlim_max < 4096 ? rl.rlim_max : 4096;
        (void)setrlimit(RLIMIT_NOFILE, &rl);
    }
    crash_install();
    NxArm32 *host = NULL;
    const char *err = a32_open_prepared(directory, &selected, &host);
#ifdef DM_RUNTIME_PROFILE
    // This entry bypasses host_preload. Give NVN's virtual-pool size test
    // the same default budget as ARM32 GetInfo, preserving an explicit budget.
    if (!err) {
        if (!g_profile.app_pool) g_profile.app_pool = DM_SWITCH_APP_POOL;
        snprintf(g_profile.id, sizeof g_profile.id, "%016llX", (unsigned long long)selected.title);
        fprintf(stderr, "[a32] verified title %s update %u, shader library %s\n",
                g_profile.id, selected.version, getenv("DM_VK_SHLIB") ? "selected" : "unavailable");
        fprintf(stderr, "[a32] pool budgets guest=%#llx NVN=%#llx\n",
                (unsigned long long)DM_SWITCH_APP_POOL, (unsigned long long)g_profile.app_pool);
    }
#endif
    if (!err) {
        hid_keys_init();
        vka_a32_start_trace();
        err = a32_run_main(host);
    }
    nxhost_arm32_close(host);
    if (err) {
        fprintf(stderr, "[a32] FAIL %s\n", err);
        return 1;
    }
    fprintf(stderr, "[a32] prepared package verified | guest exited\n");
    return 0;
}

// Look up PN's existing overrides. Only signature-checked names in the
// generated force table are eligible for ARM32 dispatch.
void *a32_find_host(const char *name) {
    unsigned long bytes = 0;
    const hle_force_ent *entries = plat_table("swforce", &bytes);
    if (!entries || bytes % sizeof *entries) return NULL;
    for (size_t i = 0; i < bytes / sizeof *entries; ++i)
        if (!strcmp(entries[i].name, name)) return entries[i].fn;
    return NULL;
}

void a32_guest_write_prepare(void *addr, size_t len) {
    dm_guest_write_prepare(addr, len);
}

void a32_thread_fault_init(void) {
    crash_thread_init();
}
