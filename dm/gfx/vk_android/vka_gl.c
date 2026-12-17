// PEANUTS: EGL and OpenGL ES forwarding on Android, and the GL side of NVN's GL interop (hle_nvn.c "GL interop").
// Some NVN games draw part of the frame with OpenGL through EGL: NARUTO X BORUTO Ultimate Ninja STORM CONNECTIONS draws its whole UI with Scaleform's GL renderer (90 GL ES 3.0 functions,
// counted with dm/tools/loader_census.py) into one texture that NVN samples over the 3D frame, with fences both ways. NVIDIA's GL driver (its subsdk2) is never loaded; main's EGL
// imports and eglGetProcAddress bind to the functions here (the host's import table, hle.h swhle), which forward to the phone's own EGL and OpenGL ES. Nothing here runs, and the
// system's GL libraries are not opened, until a game calls eglGetDisplay.
//   EGL: the desktop GL API (eglBindAPI EGL_OPENGL_API) becomes OpenGL ES, and in the game's attribute lists only what ES cannot take changes (the renderable type's desktop bit
//     becomes the ES 3 bit, the context's desktop profile mask goes); a context the game makes current with no surface gets a 1x1 pbuffer (eglMakeCurrent below)
//   GL: one wrapper per function the game calls, run on the thread's big host stack (hle_bigstack.c: glTexImage2D has nine arguments) with the host's FPCR (the driver's shader
//     compiler runs inside these calls: vka_fpenv.h); every other name the system has goes to its function as it is, through a stub on the big host stack
//     with the host's FPCR too (one with more than ten integer arguments gets a null pointer instead: fwd_wide, unless it has a wrapper of its own: WIDE)   // PEANUTS: WIDE
//   the shared image (nvn_gl_tex_desc): the GL texture an NVN texture names is given an AHardwareBuffer: a GL texture over it (an EGLImage) takes the game's texture name in the
//     calls that take one (glBindTexture, glFramebufferTexture2D, glDeleteTextures), with the game's current content copied in once, and the replay imports the same buffer as
//     the NVN texture's image (vka_tex.c img_create_gl). No copy per frame
//   GL -> NVN (nvn_gl_sync_from_gl): an EGL fence at the game's glFenceSync; QueueWaitSync waits for it before NVN commands that read the image are recorded
//   NVN -> GL (nvn_gl_sync_to_gl): a GLsync of this layer's own; glWaitSync / glClientWaitSync on it wait for the NVN fence on the CPU (mtl_wait)
//   a title that draws its whole frame in GL and makes no NVN calls (Demon Throttle, the OpenGL rows of the games
//     table) gets the window from the present path and is presented by the swap path at the end of this file
#include "vka.h"
#include "vka_glattr.h"
#include "vk_android.h"   // PEANUTS: nxhost_window_take_for_gl: the window the frames of a GL-only title go to, and who holds it
#include "../nvn/nvn_mtl.h"
#include "../../host/hle.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>
#include <android/hardware_buffer.h>
#include <android/native_window.h>   // PEANUTS: the window's buffer size and transform
#include <dlfcn.h>
#include <errno.h>                  // PEANUTS: the GL-only title's path (read-back files)
#include <stdio.h>                  // PEANUTS: likewise
#include <stdlib.h>                 // PEANUTS: likewise
#include <time.h>                   // PEANUTS: the wall clock the present's frames are paced against
#include <string.h>

_Static_assert(VKG_RENDERABLE_TYPE == EGL_RENDERABLE_TYPE && VKG_CONFORMANT == EGL_CONFORMANT && VKG_OPENGL_BIT == EGL_OPENGL_BIT && VKG_OPENGL_ES3_BIT == EGL_OPENGL_ES3_BIT && VKG_OPENGL_API == EGL_OPENGL_API &&
               VKG_OPENGL_ES_API == EGL_OPENGL_ES_API && VKG_CONTEXT_FLAGS == EGL_CONTEXT_FLAGS_KHR && VKG_CONTEXT_PROFILE_MASK == EGL_CONTEXT_OPENGL_PROFILE_MASK &&
               VKG_FORWARD_COMPATIBLE_BIT == EGL_CONTEXT_OPENGL_FORWARD_COMPATIBLE_BIT_KHR && VKG_NONE == EGL_NONE, "vka_glattr.h names EGL's values");
#define GLOG(...) LOG("[gl] " __VA_ARGS__)
#define GRED(...) do { static _Atomic int once_; if (!atomic_exchange(&once_, 1)) LOG("[RED] [gl] " __VA_ARGS__); } while (0)

// ---------- The system's libraries ----------
static void *g_egl_lib, *g_gles_lib;
static pthread_once_t g_lib_once = PTHREAD_ONCE_INIT;
static void lib_open(void) {
    g_egl_lib = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL);
    g_gles_lib = dlopen("libGLESv2.so", RTLD_NOW | RTLD_LOCAL);   // (libGLESv3.so is the same library)
    if (!g_egl_lib || !g_gles_lib) LOG("[RED] [gl] the system's EGL / OpenGL ES libraries did not open (%s): the game's GL calls do nothing", dlerror());
}
static __eglMustCastToProperFunctionPointerType (*r_eglGetProcAddress)(const char *);
static void *sym(const char *name) {   // a system EGL / GL function: exported, else the driver's (extensions)
    pthread_once(&g_lib_once, lib_open);
    void *f = g_egl_lib ? dlsym(g_egl_lib, name) : NULL;
    if (!f && g_gles_lib) f = dlsym(g_gles_lib, name);
    if (!f && g_egl_lib) { if (!r_eglGetProcAddress) r_eglGetProcAddress = dlsym(g_egl_lib, "eglGetProcAddress"); if (r_eglGetProcAddress) f = (void *)r_eglGetProcAddress(name); }
    return f;
}
#define REAL(name) static __typeof__(&name) r_ = NULL; if (!r_) r_ = (__typeof__(&name))sym(#name)   // r_: the system's function of that name (NULL when it has none)

// ---------- Entry points ----------
// A hooked function runs on the big host stack (the system driver's calls can be deep) with the host's FPCR around the driver's code
#define GLSTUB(fn) extern const char fn##_bs[];                                                       \
    __asm__(".text\n.p2align 2\n.globl " PLAT_ASM_SYM(fn##_bs) "\n" PLAT_ASM_HIDDEN " " PLAT_ASM_SYM(fn##_bs) "\n" PLAT_ASM_SYM(fn##_bs) ":\n" \
            "    adrp x16, " PLAT_ASM_PAGE(fn) "\n    add x16, x16, " PLAT_ASM_PAGEOFF(fn) "\n    b " PLAT_ASM_SYM(dm_bigstack_enter) "\n")
#define HOOK(name, ret, ...)                                                                       \
    static ret h_##name(__VA_ARGS__) __attribute__((used));                                       \
    GLSTUB(h_##name);                                                                              \
    PLAT_TABLE(swhle) static const hle_ent e_##name = {#name, (void *)h_##name##_bs};            \
    static ret h_##name(__VA_ARGS__)
#define FP_IN uint64_t fp_ = vka_fp_enter(vka_fp_guest())
#define FP_OUT vka_fp_leave(fp_)
#define UNPAREN(...) __VA_ARGS__
// A plain forward: the system's function with the game's arguments. Arguments narrower than 32 bits (GLboolean) are taken as uint32_t (hle.h) and passed on as they are: the callee reads the low byte
#define FWD(ret, name, params, args) HOOK(name, ret, UNPAREN params) {                                     static ret (*fwd_) params; if (!fwd_ && !(fwd_ = (ret (*) params)sym(#name))) { GRED(#name ": not in the system's OpenGL ES"); return (ret)0; }         FP_IN; ret fwd_r_ = fwd_ args; FP_OUT; return fwd_r_; }
#define FWDV(name, params, args) HOOK(name, void, UNPAREN params) {                                        static void (*fwd_) params; if (!fwd_ && !(fwd_ = (void (*) params)sym(#name))) { GRED(#name ": not in the system's OpenGL ES"); return; }         FP_IN; fwd_ args; FP_OUT; }
// PEANUTS begin: a hooked function with more than two stack-passed arguments (vka_glattr.h vkg_wide_wrapped). dm_bigstack_enter carries x0-x7 and the caller's first two stack
// slots; this stub, on the caller's stack, puts the address of the caller's stack-passed arguments (the caller's sp at the call) in the first of those slots, so the C function takes
// x0-x7 and that address as a 9th argument and reads the rest from the caller's stack (AAPCS64: one 8-byte slot each, the value in the low bytes), which stays where it is while the
// function runs on the big host stack. Off the guest block the entry jumps straight to the function with the stub's sp, where the same address is. 32 bytes: the address, a zero,
// x29 / x30; x0 comes back untouched
#define WIDESTUB(fn) extern const char fn##_ws[];                                                     \
    __asm__(".text\n.p2align 2\n.globl " PLAT_ASM_SYM(fn##_ws) "\n" PLAT_ASM_HIDDEN " " PLAT_ASM_SYM(fn##_ws) "\n" PLAT_ASM_SYM(fn##_ws) ":\n" \
            "    sub sp, sp, #32\n    stp x29, x30, [sp, #16]\n    add x29, sp, #16\n"            \
            "    add x9, sp, #32\n    stp x9, xzr, [sp]\n"                                         \
            "    adrp x16, " PLAT_ASM_PAGE(fn) "\n    add x16, x16, " PLAT_ASM_PAGEOFF(fn) "\n    bl " PLAT_ASM_SYM(dm_bigstack_enter) "\n" \
            "    ldp x29, x30, [sp, #16]\n    add sp, sp, #32\n    ret\n")
#define WIDE(name, ...)                                                                            \
    static void h_##name(__VA_ARGS__, const uint64_t *sa) __attribute__((used));                  \
    WIDESTUB(h_##name);                                                                            \
    PLAT_TABLE(swhle) static const hle_ent e_##name = {#name, (void *)h_##name##_ws};            \
    static void h_##name(__VA_ARGS__, const uint64_t *sa)
// PEANUTS end

// ---------- EGL ----------
static EGLDisplay g_dpy = EGL_NO_DISPLAY;
static EGLConfig g_ctx_cfg;   // PEANUTS: the configuration a game's context was made from (its eglCreateContext call): what take_window_at makes a compatible window surface from
static int g_surfaceless, g_fence_sync, g_native_buffer;   // (surfaceless: logged only, see eglMakeCurrent)
static int has_word(const char *list, const char *w) { size_t n = strlen(w); for (const char *p = list; p && (p = strstr(p, w)); p += n) if ((p == list || p[-1] == ' ') && (p[n] == ' ' || !p[n])) return 1; return 0; }

HOOK(eglGetDisplay, EGLDisplay, void *native) {
    (void)native;   // the game's EGL_DEFAULT_DISPLAY
    REAL(eglGetDisplay); if (!r_) return EGL_NO_DISPLAY;
    FP_IN; g_dpy = r_(EGL_DEFAULT_DISPLAY); FP_OUT;
    return g_dpy;
}
HOOK(eglInitialize, EGLBoolean, EGLDisplay d, EGLint *major, EGLint *minor) {
    REAL(eglInitialize); if (!r_) return EGL_FALSE;
    FP_IN; EGLint ma = 0, mi = 0; EGLBoolean ok = r_(d, &ma, &mi);
    if (ok) {
        REAL(eglQueryString); const char *x = r_ ? r_(d, EGL_EXTENSIONS) : NULL;
        g_surfaceless = has_word(x, "EGL_KHR_surfaceless_context");
        g_fence_sync = has_word(x, "EGL_KHR_fence_sync");
        g_native_buffer = has_word(x, "EGL_ANDROID_get_native_client_buffer") && has_word(x, "EGL_ANDROID_image_native_buffer") && has_word(x, "EGL_KHR_image_base");
        GLOG("EGL %d.%d of the system (%s): the game's OpenGL is forwarded to OpenGL ES; surfaceless contexts %d, fence syncs %d, AHardwareBuffer images %d",
             ma, mi, r_ ? r_(d, EGL_VENDOR) : "?", g_surfaceless, g_fence_sync, g_native_buffer);
    }
    FP_OUT;
    if (major) *major = ma;
    if (minor) *minor = mi;
    return ok;
}
static _Atomic unsigned g_egl_gen;   // eglTerminate's count: a thread's 1x1 pbuffer (eglMakeCurrent) made before the last one is gone with the display's other surfaces
HOOK(eglTerminate, EGLBoolean, EGLDisplay d) { REAL(eglTerminate); if (!r_) return EGL_FALSE; FP_IN; EGLBoolean ok = r_(d); FP_OUT; if (ok) atomic_fetch_add(&g_egl_gen, 1); return ok; }
HOOK(eglReleaseThread, EGLBoolean, void) { REAL(eglReleaseThread); if (!r_) return EGL_FALSE; FP_IN; EGLBoolean ok = r_(); FP_OUT; return ok; }
HOOK(eglGetError, EGLint, void) { REAL(eglGetError); return r_ ? r_() : EGL_NOT_INITIALIZED; }
// NVIDIA's driver takes the desktop GL API with ES shaders; the system's takes ES
HOOK(eglBindAPI, EGLBoolean, uint32_t api) {
    REAL(eglBindAPI); if (!r_) return EGL_FALSE;
    FP_IN; EGLBoolean ok = r_(vkg_api(api)); FP_OUT; return ok;
}
// The game's attributes with the renderable type's (and conformance's) desktop OpenGL bit replaced by the OpenGL ES 3 bit (vka_glattr.h)
HOOK(eglChooseConfig, EGLBoolean, EGLDisplay d, const EGLint *attr, EGLConfig *cfg, EGLint n, EGLint *num) {
    REAL(eglChooseConfig); if (!r_) return EGL_FALSE;
    EGLint a[64]; int k = vkg_config_attrs(attr, a, 64);
    FP_IN; EGLBoolean ok = r_(d, a, cfg, n, num); FP_OUT;
    if (!ok || (num && !*num)) GRED("eglChooseConfig: the system has no configuration for the game's attributes (%d of them)", k);
    return ok;
}
// The game's attributes without the desktop ones (the profile mask, the forward-compatible flag; vka_glattr.h); it asks for version 3
HOOK(eglCreateContext, EGLContext, EGLDisplay d, EGLConfig cfg, EGLContext share, const EGLint *attr) {
    REAL(eglCreateContext); if (!r_) return EGL_NO_CONTEXT;
    EGLint a[64]; vkg_context_attrs(attr, a, 64);
    FP_IN; EGLContext c = r_(d, cfg, share, a); FP_OUT;
    if (c == EGL_NO_CONTEXT) GRED("eglCreateContext failed (%#x)", h_eglGetError());
    else g_ctx_cfg = cfg;   // PEANUTS: kept for take_window_at: a window surface must be compatible with the context that draws into it
    return c;
}
static void fba_forget(EGLContext c);
HOOK(eglDestroyContext, EGLBoolean, EGLDisplay d, EGLContext c) {
    REAL(eglDestroyContext); if (!r_) return EGL_FALSE;
    FP_IN; EGLBoolean ok = r_(d, c); FP_OUT;
    if (ok) fba_forget(c);   // its framebuffers go with it: a later context of the same handle must not find them
    return ok;
}
// A context made current with no surface (the game's way: it draws only into framebuffer objects) gets a 1x1 pbuffer of its configuration on this thread. Qualcomm's OpenGL ES takes
// surfaceless contexts but faults reading the default framebuffer's state without one: Scaleform's glGetIntegerv(GL_RED_BITS) (main+0xd87ad4) read address 0x38 in
// libGLESv2_adreno.so (Adreno 740, V@0676.32). With the pbuffer the query answers the configuration's sizes, as the console's driver does for its surfaceless contexts
HOOK(eglMakeCurrent, EGLBoolean, EGLDisplay d, EGLSurface dr, EGLSurface rd, EGLContext c) {
    REAL(eglMakeCurrent); if (!r_) return EGL_FALSE;
    FP_IN;
    if (c != EGL_NO_CONTEXT && dr == EGL_NO_SURFACE && rd == EGL_NO_SURFACE) {
        static _Thread_local EGLSurface pb = EGL_NO_SURFACE; static _Thread_local EGLint pb_id = -1; static _Thread_local unsigned pb_gen;
        if (pb != EGL_NO_SURFACE && pb_gen != atomic_load(&g_egl_gen)) { pb = EGL_NO_SURFACE; pb_id = -1; }   // (eglTerminate destroyed it)
        __typeof__(&eglQueryContext) qc = (__typeof__(&eglQueryContext))sym("eglQueryContext");
        __typeof__(&eglChooseConfig) choose = (__typeof__(&eglChooseConfig))sym("eglChooseConfig");
        __typeof__(&eglCreatePbufferSurface) mk = (__typeof__(&eglCreatePbufferSurface))sym("eglCreatePbufferSurface");
        EGLint id = -1, n = 0; EGLConfig cfg = NULL;
        if (qc && choose && mk && qc(d, c, EGL_CONFIG_ID, &id) && (pb == EGL_NO_SURFACE || id != pb_id)) {   // (one pbuffer a thread: the contexts of one configuration share it)
            const EGLint q[] = {EGL_CONFIG_ID, id, EGL_NONE}, one[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
            unsigned gen = atomic_load(&g_egl_gen);   // (read before the pbuffer is made: an eglTerminate in between leaves it stamped stale)
            EGLSurface s = choose(d, q, &cfg, 1, &n) && n ? mk(d, cfg, one) : EGL_NO_SURFACE;
            if (s != EGL_NO_SURFACE) {   // the previous configuration's pbuffer goes (EGL keeps it until it is no longer current on this thread)
                __typeof__(&eglDestroySurface) ds = (__typeof__(&eglDestroySurface))sym("eglDestroySurface");
                if (pb != EGL_NO_SURFACE && ds) ds(d, pb);
                pb = s; pb_id = id; pb_gen = gen;
            }
            else GRED("no 1x1 pbuffer for configuration %d (%#x): the context is made current without a surface", id, h_eglGetError());
        }
        if (pb != EGL_NO_SURFACE && id == pb_id) dr = rd = pb;
    }
    EGLBoolean ok = r_(d, dr, rd, c);
    if (ok && c != EGL_NO_CONTEXT) {
        static _Atomic int told;
        __typeof__(&glGetString) gs = (__typeof__(&glGetString))sym("glGetString");
        if (gs && !atomic_exchange(&told, 1)) GLOG("context current: %s, %s (a 1x1 pbuffer stands for the game's missing surface)", (const char *)gs(GL_VERSION), (const char *)gs(GL_RENDERER));
    }
    FP_OUT;
    return ok;
}

// ---------- The shared image ----------
// A GL texture an NVN texture names (nvn_gl_tex_desc), and the textures of NVN that show it (nvn_gl_tex_bind)
typedef struct { GLuint game, ours; AHardwareBuffer *ahb; EGLImageKHR img; uint32_t w, h; } share_t;
typedef struct { uint64_t serial; AHardwareBuffer *ahb; } bind_t;
typedef struct { EGLContext ctx; GLuint fbo; GLenum att; GLuint tex; GLint level; } fbatt_t;   // the game's glFramebufferTexture2D calls: re-attached when their texture becomes shared
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static share_t g_sh[8]; static int g_nsh;
static bind_t g_bind[32]; static int g_nbind;
static fbatt_t g_fba[64]; static int g_nfba;
static _Atomic int g_any_share;   // a share exists: the name-taking calls look names up
static _Atomic int g_any_bind;    // an NVN texture of a GL texture was made: nvn_gl_tex_release looks serials up (other games never take g_mu there)
static _Thread_local GLenum g_pend_err;   // an error this layer's own check took from the driver, given to the game's next glGetError

static void fba_forget(EGLContext c) {
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < g_nfba; i++) if (g_fba[i].ctx == c) g_fba[i--] = g_fba[--g_nfba];
    pthread_mutex_unlock(&g_mu);
}
static GLuint ours_of(GLuint game) {   // caller holds g_mu
    for (int i = 0; i < g_nsh; i++) if (g_sh[i].game == game) return g_sh[i].ours;
    return game;
}
static GLuint remap(GLuint name) {
    if (!name || !atomic_load_explicit(&g_any_share, memory_order_acquire)) return name;
    pthread_mutex_lock(&g_mu); GLuint r = ours_of(name); pthread_mutex_unlock(&g_mu); return r;
}

typedef struct {
    __typeof__(&glGetIntegerv) GetIntegerv; __typeof__(&glBindTexture) BindTexture; __typeof__(&glGetTexLevelParameteriv) GetTexLevelParameteriv;
    __typeof__(&glGetTexParameteriv) GetTexParameteriv; __typeof__(&glTexParameteri) TexParameteri; __typeof__(&glGenTextures) GenTextures; __typeof__(&glDeleteTextures) DeleteTextures;
    __typeof__(&glCopyImageSubData) CopyImageSubData; __typeof__(&glBindFramebuffer) BindFramebuffer; __typeof__(&glFramebufferTexture2D) FramebufferTexture2D;
    __typeof__(&glGetError) GetError; __typeof__(&glFlush) Flush; __typeof__(&glFinish) Finish;
    PFNGLEGLIMAGETARGETTEXSTORAGEEXTPROC ImageTexStorage; PFNGLEGLIMAGETARGETTEXTURE2DOESPROC ImageTexture2D;
    PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC NativeClientBuffer; PFNEGLCREATEIMAGEKHRPROC CreateImage; PFNEGLDESTROYIMAGEKHRPROC DestroyImage;
    PFNEGLCREATESYNCKHRPROC CreateSync; PFNEGLCLIENTWAITSYNCKHRPROC ClientWaitSync; PFNEGLDESTROYSYNCKHRPROC DestroySync;
    __typeof__(&eglGetCurrentContext) CurrentContext;
} glfn_t;
static glfn_t G;
static pthread_once_t g_fn_once = PTHREAD_ONCE_INIT;
static void fn_load(void) {
#define L(f, n) G.f = (__typeof__(G.f))sym(n)
    L(GetIntegerv, "glGetIntegerv"); L(BindTexture, "glBindTexture"); L(GetTexLevelParameteriv, "glGetTexLevelParameteriv"); L(GetTexParameteriv, "glGetTexParameteriv");
    L(TexParameteri, "glTexParameteri"); L(GenTextures, "glGenTextures"); L(DeleteTextures, "glDeleteTextures"); L(CopyImageSubData, "glCopyImageSubData");
    L(BindFramebuffer, "glBindFramebuffer"); L(FramebufferTexture2D, "glFramebufferTexture2D"); L(GetError, "glGetError"); L(Flush, "glFlush"); L(Finish, "glFinish");
    L(ImageTexStorage, "glEGLImageTargetTexStorageEXT"); L(ImageTexture2D, "glEGLImageTargetTexture2DOES");
    L(NativeClientBuffer, "eglGetNativeClientBufferANDROID"); L(CreateImage, "eglCreateImageKHR"); L(DestroyImage, "eglDestroyImageKHR");
    L(CreateSync, "eglCreateSyncKHR"); L(ClientWaitSync, "eglClientWaitSyncKHR"); L(DestroySync, "eglDestroySyncKHR"); L(CurrentContext, "eglGetCurrentContext");
#undef L
}

static void share_free(share_t *s) {   // caller holds g_mu, with a context current (GL objects); the NVN textures' imports keep their own references to the buffer
    if (s->ours && G.DeleteTextures) G.DeleteTextures(1, &s->ours);
    if (s->img != EGL_NO_IMAGE_KHR && G.DestroyImage) G.DestroyImage(g_dpy, s->img);
    if (s->ahb) AHardwareBuffer_release(s->ahb);
    *s = g_sh[--g_nsh];
}
// The game's texture name -> a GL texture over a new AHardwareBuffer of its size, with its content; the game's FBOs that attach it attach ours. Caller holds g_mu
static share_t *share_make(GLuint game, uint32_t w, uint32_t h) {
    if (g_nsh == (int)(sizeof g_sh / sizeof *g_sh)) { GRED("more than %d GL textures shared with NVN at once: not shared", g_nsh); return NULL; }
    if (!g_native_buffer || !G.NativeClientBuffer || !G.CreateImage || !(G.ImageTexStorage || G.ImageTexture2D)) {
        GRED("the system's EGL cannot make an image of an AHardwareBuffer: GL texture %u is not shared with NVN (its NVN texture stays empty)", game); return NULL; }
    // CPU_READ_RARELY: a linear buffer (Qualcomm's allocator compresses GPU-only RGBA8 buffers), the one layout both GL and Vulkan drivers read the same way without metadata
    AHardwareBuffer_Desc ad = {.width = w, .height = h, .layers = 1, .format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
                               .usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT | AHARDWAREBUFFER_USAGE_CPU_READ_RARELY};
    share_t s = {.game = game, .img = EGL_NO_IMAGE_KHR, .w = w, .h = h};
    int e = AHardwareBuffer_allocate(&ad, &s.ahb);
    if (e || !s.ahb) { GRED("AHardwareBuffer_allocate %ux%u RGBA8: %d: GL texture %u is not shared with NVN", w, h, e, game); return NULL; }
    const EGLint ia[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
    s.img = G.CreateImage(g_dpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, G.NativeClientBuffer(s.ahb), ia);
    if (s.img == EGL_NO_IMAGE_KHR) { GRED("eglCreateImageKHR of an AHardwareBuffer failed (%#x): GL texture %u is not shared with NVN", h_eglGetError(), game); AHardwareBuffer_release(s.ahb); return NULL; }
    GLint was = 0, minf = GL_LINEAR, magf = GL_LINEAR, ws = GL_CLAMP_TO_EDGE, wt = GL_CLAMP_TO_EDGE;
    G.GetIntegerv(GL_TEXTURE_BINDING_2D, &was);
    G.BindTexture(GL_TEXTURE_2D, game);
    G.GetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &minf); G.GetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &magf);
    G.GetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, &ws); G.GetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, &wt);
    G.GenTextures(1, &s.ours);
    G.BindTexture(GL_TEXTURE_2D, s.ours);
    if (G.ImageTexStorage) G.ImageTexStorage(GL_TEXTURE_2D, s.img, NULL); else G.ImageTexture2D(GL_TEXTURE_2D, s.img);   // immutable like the game's own (glTexStorage2D), where the driver can
    G.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, minf); G.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, magf);
    G.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, ws); G.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wt);
    G.BindTexture(GL_TEXTURE_2D, (GLuint)was);
    GLenum err = G.GetError();
    if (err) { GRED("the GL texture over the AHardwareBuffer: GL error %#x: GL texture %u is not shared with NVN", err, game); g_sh[g_nsh++] = s; share_free(&g_sh[g_nsh - 1]); return NULL; }
    if (G.CopyImageSubData) G.CopyImageSubData(game, GL_TEXTURE_2D, 0, 0, 0, 0, s.ours, GL_TEXTURE_2D, 0, 0, 0, 0, (GLsizei)w, (GLsizei)h, 1);   // what the game drew into it so far (its clear)
    // The game's framebuffers of this context that attach its texture attach ours (both bindings restored)
    EGLContext ctx = G.CurrentContext(); GLint dfb = 0, rfb = 0; int moved = 0;
    G.GetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &dfb); G.GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &rfb);
    for (int i = 0; i < g_nfba; i++) if (g_fba[i].tex == game) {
        if (g_fba[i].ctx != ctx) { GRED("GL texture %u is attached to a framebuffer of another context: that framebuffer keeps drawing into the unshared texture", game); continue; }
        G.BindFramebuffer(GL_FRAMEBUFFER, g_fba[i].fbo); G.FramebufferTexture2D(GL_FRAMEBUFFER, g_fba[i].att, GL_TEXTURE_2D, s.ours, g_fba[i].level); moved++;
    }
    G.BindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)dfb); G.BindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)rfb);
    if ((err = G.GetError())) GRED("sharing GL texture %u: GL error %#x after the copy and %d framebuffer attachments", game, err, moved);
    g_sh[g_nsh++] = s; atomic_store_explicit(&g_any_share, 1, memory_order_release);
    GLOG("GL texture %u (%ux%u RGBA8) shared with NVN through an AHardwareBuffer: GL draws into texture %u over it (%d framebuffer attachments moved)", game, w, h, s.ours, moved);
    return &g_sh[g_nsh - 1];
}

// hle_nvn.c calls these on the game thread's own stack; the parts that call into the system's drivers (gralloc, EGL, GL) run on its big host stack, as the hooked functions do
#define BIG(fn, ret, ...) static ret fn(__VA_ARGS__) __attribute__((used)); GLSTUB(fn)
BIG(tex_desc, int, uint32_t name, nvn_texdesc *d);
BIG(sync_from_gl, uint64_t, const void *glsync);
BIG(sync_wait, int, uint64_t h, uint64_t timeout_ns);
BIG(sync_free, void, uint64_t h);
int nvn_gl_tex_desc(uint32_t name, nvn_texdesc *d) { return ((int (*)(uint32_t, nvn_texdesc *))(const void *)tex_desc_bs)(name, d); }
uint64_t nvn_gl_sync_from_gl(const void *glsync) { return ((uint64_t (*)(const void *))(const void *)sync_from_gl_bs)(glsync); }
int nvn_gl_sync_wait(uint64_t h, uint64_t timeout_ns) { return ((int (*)(uint64_t, uint64_t))(const void *)sync_wait_bs)(h, timeout_ns); }
void nvn_gl_sync_free(uint64_t h) { ((void (*)(uint64_t))(const void *)sync_free_bs)(h); }

// hle_nvn.c: the NVN description of the GL texture `name` (TextureBuilderSetGLTextureName), and the shared image made for it
static int tex_desc(uint32_t name, nvn_texdesc *d) {
    pthread_once(&g_fn_once, fn_load);
    if (!G.CurrentContext || G.CurrentContext() == EGL_NO_CONTEXT || !G.GetTexLevelParameteriv) { GRED("TextureBuilderSetGLTextureName(%u) with no GL context current on the thread: not shared", name); return 0; }
    FP_IN;
    pthread_mutex_lock(&g_mu);
    share_t *s = NULL; for (int i = 0; i < g_nsh; i++) if (g_sh[i].game == name) s = &g_sh[i];
    GLint w = 0, h = 0, fmt = 0, lv = 1, was = 0;
    if (!s) {
        // errors the game has pending stay the game's (its next glGetError gets the first), and this layer's checks below see only their own
        for (int k = 0; k < 8 && G.GetError; k++) { GLenum pre = G.GetError(); if (!pre) break; if (!g_pend_err) g_pend_err = pre; }
        G.GetIntegerv(GL_TEXTURE_BINDING_2D, &was); G.BindTexture(GL_TEXTURE_2D, name);
        G.GetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w); G.GetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &h);
        G.GetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &fmt); G.GetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_IMMUTABLE_LEVELS, &lv);
        G.BindTexture(GL_TEXTURE_2D, (GLuint)was);
        GLenum err = G.GetError();
        if (err || w <= 0 || h <= 0) GRED("TextureBuilderSetGLTextureName(%u): not a 2D texture with storage (GL error %#x, %dx%d): not shared", name, err, w, h);
        else if (fmt != GL_RGBA8) GRED("TextureBuilderSetGLTextureName(%u): internal format %#x: only GL_RGBA8 is shared", name, fmt);
        else { if (lv > 1) GRED("GL texture %u has %d levels: only level 0 is shared with NVN", name, lv); s = share_make(name, (uint32_t)w, (uint32_t)h); }
    }
    if (s) { d->target = NVN_TEXTURE_TARGET_2D; d->format = NVN_FORMAT_RGBA8; d->width = s->w; d->height = s->h; d->depth = 1; d->levels = 1; d->samples = 0; d->stride = 0; }
    pthread_mutex_unlock(&g_mu);
    FP_OUT;
    return s != NULL;
}
void nvn_gl_tex_bind(uint64_t serial, uint32_t name) {
    pthread_mutex_lock(&g_mu);
    share_t *s = NULL; for (int i = 0; i < g_nsh; i++) if (g_sh[i].game == name) s = &g_sh[i];
    if (s && g_nbind < (int)(sizeof g_bind / sizeof *g_bind)) { AHardwareBuffer_acquire(s->ahb); g_bind[g_nbind++] = (bind_t){serial, s->ahb}; atomic_store(&g_any_bind, 1); }
    else if (s) GRED("more than %d NVN textures of GL textures: serial %llu stays empty", g_nbind, (unsigned long long)serial);
    pthread_mutex_unlock(&g_mu);
    if (s && !V.gl_ahb) GRED("the Vulkan driver cannot import AHardwareBuffers (VK_ANDROID_external_memory_android_hardware_buffer): NVN shows nothing of GL texture %u", name);
}
void nvn_gl_tex_release(uint64_t serial) {
    if (!atomic_load_explicit(&g_any_bind, memory_order_acquire)) return;   // (every TextureFinalize of every game comes here)
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < g_nbind; i++) if (g_bind[i].serial == serial) { AHardwareBuffer_release(g_bind[i].ahb); g_bind[i--] = g_bind[--g_nbind]; }
    pthread_mutex_unlock(&g_mu);
}
// vka_tex.c: the buffer of an NVN texture made from a GL texture, acquired (the caller releases it); NULL for any other texture
AHardwareBuffer *vka_gl_ahb(uint64_t serial) {
    AHardwareBuffer *b = NULL;
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < g_nbind && !b; i++) if (g_bind[i].serial == serial) { b = g_bind[i].ahb; AHardwareBuffer_acquire(b); }
    pthread_mutex_unlock(&g_mu);
    return b;
}

// ---------- Syncs ----------
// GL -> NVN: an EGL fence right after the game's glFenceSync and glFlush (the same point in the GL stream). Without fence syncs: glFinish here, and a handle that is already signalled
#define SYNC_DONE 1u
static uint64_t sync_from_gl(const void *glsync) {
    (void)glsync;
    pthread_once(&g_fn_once, fn_load);
    FP_IN; uint64_t h = 0;
    EGLSyncKHR s = g_fence_sync && G.CreateSync ? G.CreateSync(g_dpy, EGL_SYNC_FENCE_KHR, NULL) : EGL_NO_SYNC_KHR;
    if (s != EGL_NO_SYNC_KHR) { if (G.Flush) G.Flush(); h = (uint64_t)(uintptr_t)s; }
    else { GRED("no EGL fence sync (%#x): GL finishes on the CPU at every SyncInitializeFromFencedGLSync", h_eglGetError()); if (G.Finish) G.Finish(); h = SYNC_DONE; }
    FP_OUT;
    return h;
}
static int sync_wait(uint64_t h, uint64_t timeout_ns) {
    if (h == SYNC_DONE) return 1;
    if (!h || !G.ClientWaitSync) return 0;
    FP_IN; EGLint r = G.ClientWaitSync(g_dpy, (EGLSyncKHR)(uintptr_t)h, 0, timeout_ns == UINT64_MAX ? EGL_FOREVER_KHR : (EGLTimeKHR)timeout_ns); FP_OUT;
    if (r == EGL_FALSE) GRED("eglClientWaitSyncKHR failed (%#x)", h_eglGetError());
    return r == EGL_CONDITION_SATISFIED_KHR;
}
static void sync_free(uint64_t h) { if (h && h != SYNC_DONE && G.DestroySync) { FP_IN; G.DestroySync(g_dpy, (EGLSyncKHR)(uintptr_t)h); FP_OUT; } }

// NVN -> GL: GLsync handles of this layer, which glWaitSync / glClientWaitSync / glDeleteSync / glIsSync recognize by address; any other GLsync is the system's
typedef struct { uint64_t fence; uint32_t fenced, used; } nsync_t;
static nsync_t g_ns[64];
static nsync_t *ns_of(const void *p) { return (const char *)p >= (const char *)g_ns && (const char *)p < (const char *)(g_ns + 64) ? (nsync_t *)p : NULL; }
uint64_t nvn_gl_sync_to_gl(uint64_t fence, uint32_t fenced) {
    pthread_mutex_lock(&g_mu);
    nsync_t *s = NULL; for (int i = 0; i < 64 && !s; i++) if (!g_ns[i].used) s = &g_ns[i];
    if (s) *s = (nsync_t){fence, fenced, 1};
    pthread_mutex_unlock(&g_mu);
    if (!s) GRED("SyncCreateGLSync: 64 of its GL syncs are alive (the game deletes none?): no more");
    return (uint64_t)(uintptr_t)s;
}
static int ns_wait(const nsync_t *s, uint64_t timeout_ns) { return s->fenced == 2 ? mtl_wait_acq(s->fence, timeout_ns) : mtl_wait(s->fence, timeout_ns); }

// ---------- GL ----------
HOOK(glGetError, GLenum, void) {
    if (g_pend_err) { GLenum e = g_pend_err; g_pend_err = 0; return e; }
    REAL(glGetError); if (!r_) return GL_NO_ERROR;
    FP_IN; GLenum e = r_(); FP_OUT; return e;
}
HOOK(glBindTexture, void, GLenum target, GLuint name) { REAL(glBindTexture); if (!r_) return; FP_IN; r_(target, remap(name)); FP_OUT; }
HOOK(glFramebufferTexture2D, void, GLenum target, GLenum att, GLenum textarget, GLuint tex, GLint level) {
    REAL(glFramebufferTexture2D); if (!r_) return;
    pthread_once(&g_fn_once, fn_load);
    FP_IN;
    GLint fbo = 0; G.GetIntegerv(target == GL_READ_FRAMEBUFFER ? GL_READ_FRAMEBUFFER_BINDING : GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    EGLContext ctx = G.CurrentContext ? G.CurrentContext() : EGL_NO_CONTEXT;
    pthread_mutex_lock(&g_mu);
    int i = 0; while (i < g_nfba && !(g_fba[i].ctx == ctx && g_fba[i].fbo == (GLuint)fbo && g_fba[i].att == att)) i++;
    if (tex && i == g_nfba && g_nfba < 64) g_nfba++;
    if (tex && i < g_nfba) g_fba[i] = (fbatt_t){ctx, (GLuint)fbo, att, tex, level};
    else if (!tex && i < g_nfba) g_fba[i] = g_fba[--g_nfba];
    GLuint t = ours_of(tex);
    pthread_mutex_unlock(&g_mu);
    r_(target, att, textarget, t, level);
    FP_OUT;
}
HOOK(glDeleteFramebuffers, void, GLsizei n, const GLuint *fbs) {
    REAL(glDeleteFramebuffers); if (!r_) return;
    pthread_once(&g_fn_once, fn_load);
    EGLContext ctx = G.CurrentContext ? G.CurrentContext() : EGL_NO_CONTEXT;
    pthread_mutex_lock(&g_mu);
    for (GLsizei k = 0; k < n && fbs; k++) for (int i = 0; i < g_nfba; i++) if (g_fba[i].ctx == ctx && g_fba[i].fbo == fbs[k]) g_fba[i--] = g_fba[--g_nfba];
    pthread_mutex_unlock(&g_mu);
    FP_IN; r_(n, fbs); FP_OUT;
}
// The game's texture goes, and with it a shared one over it (the NVN texture's image keeps its own reference to the buffer until the game finalizes it)
HOOK(glDeleteTextures, void, GLsizei n, const GLuint *names) {
    REAL(glDeleteTextures); if (!r_) return;
    FP_IN;
    if (atomic_load_explicit(&g_any_share, memory_order_acquire)) {
        pthread_once(&g_fn_once, fn_load);
        pthread_mutex_lock(&g_mu);
        for (GLsizei k = 0; k < n && names; k++) {
            for (int i = 0; i < g_nsh; i++) if (g_sh[i].game == names[k]) { GLOG("GL texture %u deleted: its shared image goes", names[k]); share_free(&g_sh[i]); break; }
            for (int i = 0; i < g_nfba; i++) if (g_fba[i].tex == names[k]) g_fba[i--] = g_fba[--g_nfba];
        }
        pthread_mutex_unlock(&g_mu);
    }
    r_(n, names);
    FP_OUT;
}
// The game's syncs are the system's; this layer's own (SyncCreateGLSync) wait for an NVN fence on the CPU
HOOK(glWaitSync, void, GLsync s, GLbitfield flags, GLuint64 timeout) {
    nsync_t *o = ns_of(s);
    if (o) { if (!ns_wait(o, 5000000000ull)) GRED("glWaitSync on an NVN fence: not reached in 5 s, GL goes on"); return; }
    REAL(glWaitSync); if (!r_) return; FP_IN; r_(s, flags, timeout); FP_OUT;
}
HOOK(glClientWaitSync, GLenum, GLsync s, GLbitfield flags, GLuint64 timeout) {
    nsync_t *o = ns_of(s);
    if (o) return ns_wait(o, 0) ? GL_ALREADY_SIGNALED : ns_wait(o, timeout) ? GL_CONDITION_SATISFIED : GL_TIMEOUT_EXPIRED;
    REAL(glClientWaitSync); if (!r_) return GL_WAIT_FAILED; FP_IN; GLenum r = r_(s, flags, timeout); FP_OUT; return r;
}
HOOK(glDeleteSync, void, GLsync s) {
    nsync_t *o = ns_of(s);
    if (o) { pthread_mutex_lock(&g_mu); o->used = 0; pthread_mutex_unlock(&g_mu); return; }
    REAL(glDeleteSync); if (!r_) return; FP_IN; r_(s); FP_OUT;
}
HOOK(glIsSync, GLboolean, GLsync s) { if (ns_of(s)) return ns_of(s)->used ? GL_TRUE : GL_FALSE; REAL(glIsSync); if (!r_) return GL_FALSE; FP_IN; GLboolean r = r_(s); FP_OUT; return r; }
// A compressed format the system's driver lacks (the console's driver had BC): said once per format, the error kept for the game's glGetError
HOOK(glCompressedTexImage2D, void, GLenum target, GLint level, GLenum fmt, GLsizei w, GLsizei h, GLint border, GLsizei size, const void *data) {
    REAL(glCompressedTexImage2D); if (!r_) return;
    pthread_once(&g_fn_once, fn_load);
    FP_IN; r_(target, level, fmt, w, h, border, size, data); GLenum e = G.GetError ? G.GetError() : 0; FP_OUT;
    if (e) {
        static uint32_t seen[16]; static int nseen; int k = 0;
        pthread_mutex_lock(&g_mu); while (k < nseen && seen[k] != fmt) k++; int fresh = k == nseen && nseen < 16; if (fresh) seen[nseen++] = fmt; pthread_mutex_unlock(&g_mu);
        if (fresh) LOG("[RED] [gl] glCompressedTexImage2D format %#x %dx%d: GL error %#x (the system's OpenGL ES may not have the format)", fmt, w, h, e);
        if (!g_pend_err) g_pend_err = e;
    }
}

// PEANUTS begin: the functions with more than two stack-passed arguments (vkg_wide_wrapped), each under its own name: an extension name the system lacks gets a null pointer
// (eglGetProcAddress). glTexSubImage3D writes the bound texture as glTexSubImage2D does (glBindTexture already gave the driver the shared texture's name); glCopyImageSubData
// names its textures itself, so a texture shared with NVN is copied from / to the texture over the shared image, as glBindTexture does (a renderbuffer's name stays)
#define WIDE_TEXSUB3D(name, fty, last_ty) WIDE(name, GLenum t, GLint l, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d) {                              \
        static fty f_; if (!f_ && !(f_ = (fty)sym(#name))) { GRED(#name ": not in the system's OpenGL ES"); return; }                                            \
        FP_IN; f_(t, l, x, y, z, w, h, d, (GLenum)sa[0], (last_ty)sa[1], (const void *)(uintptr_t)sa[2]); FP_OUT; }
WIDE_TEXSUB3D(glTexSubImage3D, PFNGLTEXSUBIMAGE3DOESPROC, GLenum)
WIDE_TEXSUB3D(glTexSubImage3DOES, PFNGLTEXSUBIMAGE3DOESPROC, GLenum)
WIDE_TEXSUB3D(glCompressedTexSubImage3D, PFNGLCOMPRESSEDTEXSUBIMAGE3DOESPROC, GLsizei)
WIDE_TEXSUB3D(glCompressedTexSubImage3DOES, PFNGLCOMPRESSEDTEXSUBIMAGE3DOESPROC, GLsizei)
#define WIDE_COPYIMAGE(name) WIDE(name, GLuint sn, GLenum st, GLint sl, GLint sx, GLint sy, GLint sz, GLuint dn, GLenum dt) {                                       \
        static PFNGLCOPYIMAGESUBDATAEXTPROC f_; if (!f_ && !(f_ = (PFNGLCOPYIMAGESUBDATAEXTPROC)sym(#name))) { GRED(#name ": not in the system's OpenGL ES"); return; } \
        GLuint s_ = st == GL_RENDERBUFFER ? sn : remap(sn), d_ = dt == GL_RENDERBUFFER ? dn : remap(dn);                                                       \
        FP_IN; f_(s_, st, sl, sx, sy, sz, d_, dt, (GLint)sa[0], (GLint)sa[1], (GLint)sa[2], (GLint)sa[3], (GLsizei)sa[4], (GLsizei)sa[5], (GLsizei)sa[6]); FP_OUT; }
WIDE_COPYIMAGE(glCopyImageSubData)
WIDE_COPYIMAGE(glCopyImageSubDataEXT)
WIDE_COPYIMAGE(glCopyImageSubDataOES)
// PEANUTS end

// The rest of the functions the game calls, forwarded as they are
FWDV(glActiveTexture, (GLenum t), (t))
FWDV(glAttachShader, (GLuint p, GLuint s), (p, s))
FWDV(glBindAttribLocation, (GLuint p, GLuint i, const GLchar *n), (p, i, n))
FWDV(glBindBuffer, (GLenum t, GLuint b), (t, b))
// PEANUTS: which framebuffer the game draws to, for the frame read-back of a GL-only title (read_back_frame below)
static unsigned g_draw_fb;
HOOK(glBindFramebuffer, void, GLenum t, GLuint f) {
    REAL(glBindFramebuffer); if (!r_) return;
    FP_IN; r_(t, f); FP_OUT;
    if (f && (t == GL_FRAMEBUFFER || t == GL_DRAW_FRAMEBUFFER)) g_draw_fb = f;
}
FWDV(glBindRenderbuffer, (GLenum t, GLuint r), (t, r))
FWDV(glBlendEquation, (GLenum m), (m))
FWDV(glBlendEquationSeparate, (GLenum a, GLenum b), (a, b))
FWDV(glBlendFunc, (GLenum s, GLenum d), (s, d))
FWDV(glBlendFuncSeparate, (GLenum a, GLenum b, GLenum c, GLenum d), (a, b, c, d))
FWDV(glBufferData, (GLenum t, GLsizeiptr n, const void *p, GLenum u), (t, n, p, u))
FWDV(glBufferSubData, (GLenum t, GLintptr o, GLsizeiptr n, const void *p), (t, o, n, p))
FWD(GLenum, glCheckFramebufferStatus, (GLenum t), (t))
FWDV(glClear, (GLbitfield m), (m))
FWDV(glClearDepthf, (GLfloat d), (d))    // PEANUTS: the names GameMaker's runner imports directly
FWDV(glClearStencil, (GLint s), (s))
FWDV(glClearColor, (GLfloat r, GLfloat g, GLfloat b, GLfloat a), (r, g, b, a))
FWDV(glColorMask, (uint32_t r, uint32_t g, uint32_t b, uint32_t a), (r, g, b, a))
FWDV(glCompileShader, (GLuint s), (s))
FWD(GLuint, glCreateProgram, (void), ())
FWD(GLuint, glCreateShader, (GLenum t), (t))
FWDV(glDeleteBuffers, (GLsizei n, const GLuint *b), (n, b))
FWDV(glDeleteProgram, (GLuint p), (p))
FWDV(glDeleteRenderbuffers, (GLsizei n, const GLuint *r), (n, r))
FWDV(glDeleteShader, (GLuint s), (s))
FWDV(glDepthFunc, (GLenum f), (f))
FWDV(glDepthMask, (uint32_t f), (f))
FWDV(glDisable, (GLenum c), (c))
FWDV(glDisableVertexAttribArray, (GLuint i), (i))
FWDV(glDepthRangef, (GLfloat n), (n))    // PEANUTS
FWDV(glDrawArrays, (GLenum m, GLint f, GLsizei n), (m, f, n))
FWDV(glDrawElements, (GLenum m, GLsizei n, GLenum t, const void *i), (m, n, t, i))
FWDV(glEnable, (GLenum c), (c))
FWDV(glEnableVertexAttribArray, (GLuint i), (i))
FWD(GLsync, glFenceSync, (GLenum c, GLbitfield f), (c, f))
FWDV(glFinish, (void), ())
FWDV(glFlush, (void), ())
FWDV(glFramebufferRenderbuffer, (GLenum t, GLenum a, GLenum rt, GLuint r), (t, a, rt, r))
FWDV(glGenBuffers, (GLsizei n, GLuint *b), (n, b))
FWDV(glGenFramebuffers, (GLsizei n, GLuint *f), (n, f))
FWDV(glGenRenderbuffers, (GLsizei n, GLuint *r), (n, r))
FWDV(glGenTextures, (GLsizei n, GLuint *t), (n, t))
FWDV(glGenerateMipmap, (GLenum t), (t))
FWDV(glGetActiveUniform, (GLuint p, GLuint i, GLsizei n, GLsizei *len, GLint *sz, GLenum *ty, GLchar *name), (p, i, n, len, sz, ty, name))
FWDV(glGetFloatv, (GLenum p, GLfloat *v), (p, v))
FWDV(glGetFramebufferAttachmentParameteriv, (GLenum t, GLenum a, GLenum p, GLint *v), (t, a, p, v))
FWDV(glGetIntegerv, (GLenum p, GLint *v), (p, v))
FWDV(glGetProgramInfoLog, (GLuint p, GLsizei n, GLsizei *len, GLchar *log), (p, n, len, log))
FWDV(glGetProgramiv, (GLuint p, GLenum q, GLint *v), (p, q, v))
FWDV(glGetRenderbufferParameteriv, (GLenum t, GLenum p, GLint *v), (t, p, v))
FWDV(glGetShaderInfoLog, (GLuint s, GLsizei n, GLsizei *len, GLchar *log), (s, n, len, log))
FWDV(glGetShaderiv, (GLuint s, GLenum q, GLint *v), (s, q, v))
FWD(const GLubyte *, glGetString, (GLenum n), (n))
FWDV(glGetTexParameteriv, (GLenum t, GLenum p, GLint *v), (t, p, v))
FWD(GLint, glGetUniformLocation, (GLuint p, const GLchar *n), (p, n))
FWD(GLboolean, glIsFramebuffer, (GLuint f), (f))
FWD(GLboolean, glIsProgram, (GLuint p), (p))
FWD(GLboolean, glIsRenderbuffer, (GLuint r), (r))
FWDV(glLinkProgram, (GLuint p), (p))
FWDV(glPixelStorei, (GLenum p, GLint v), (p, v))
FWDV(glReadPixels, (GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum t, void *p), (x, y, w, h, f, t, p))
FWDV(glReleaseShaderCompiler, (void), ())
FWDV(glRenderbufferStorage, (GLenum t, GLenum f, GLsizei w, GLsizei h), (t, f, w, h))
FWDV(glScissor, (GLint x, GLint y, GLsizei w, GLsizei h), (x, y, w, h))
FWDV(glShaderSource, (GLuint s, GLsizei n, const GLchar *const *src, const GLint *len), (s, n, src, len))
FWDV(glStencilFunc, (GLenum f, GLint r, GLuint m), (f, r, m))
FWDV(glStencilMask, (GLuint m), (m))
FWDV(glStencilOp, (GLenum a, GLenum b, GLenum c), (a, b, c))
FWDV(glTexImage2D, (GLenum t, GLint l, GLint ifmt, GLsizei w, GLsizei h, GLint b, GLenum f, GLenum ty, const void *p), (t, l, ifmt, w, h, b, f, ty, p))
FWDV(glTexParameterf, (GLenum t, GLenum p, GLfloat v), (t, p, v))   // PEANUTS
FWDV(glTexParameteri, (GLenum t, GLenum p, GLint v), (t, p, v))
FWDV(glTexStorage2D, (GLenum t, GLsizei l, GLenum f, GLsizei w, GLsizei h), (t, l, f, w, h))
FWDV(glTexSubImage2D, (GLenum t, GLint l, GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum ty, const void *p), (t, l, x, y, w, h, f, ty, p))
FWDV(glUniform1f, (GLint l, GLfloat a), (l, a))
FWDV(glUniform1fv, (GLint l, GLsizei n, const GLfloat *v), (l, n, v))
FWDV(glUniform1i, (GLint l, GLint a), (l, a))
FWDV(glUniform1iv, (GLint l, GLsizei n, const GLint *v), (l, n, v))
FWDV(glUniform2f, (GLint l, GLfloat a, GLfloat b), (l, a, b))
FWDV(glUniform2fv, (GLint l, GLsizei n, const GLfloat *v), (l, n, v))
FWDV(glUniform3fv, (GLint l, GLsizei n, const GLfloat *v), (l, n, v))
FWDV(glUniform4fv, (GLint l, GLsizei n, const GLfloat *v), (l, n, v))
FWDV(glUniformMatrix4fv, (GLint l, GLsizei n, uint32_t tr, const GLfloat *v), (l, n, tr, v))
FWDV(glUseProgram, (GLuint p), (p))
FWDV(glVertexAttribPointer, (GLuint i, GLint sz, GLenum t, uint32_t norm, GLsizei st, const void *p), (i, sz, t, norm, st, p))
// PEANUTS: the largest viewport is the picture's size of a GL-only title: what its window buffer is sized by
// (take_window_at below); a game narrows its viewports for its passes
static int g_vp[4];
static int vp_logged;
HOOK(glViewport, void, GLint x, GLint y, GLsizei w, GLsizei h) {
    REAL(glViewport); if (!r_) return;
    if (!vp_logged++) GLOG("the game's viewport: %dx%d at %d,%d", w, h, x, y);
    if (w > g_vp[2]) g_vp[2] = w;
    if (h > g_vp[3]) g_vp[3] = h;
    FP_IN; r_(x, y, w, h); FP_OUT;
}

// Every other GL name the game asks for that the system's OpenGL ES has: a stub of its own that runs the system's function as it is, on the big host stack (the registers and two
// stack slots carried over). The functions the code reaches through its GOT (loader_census.py) are wrapped above; Scaleform also keeps pointers in objects of its own and calls
// them from there (glGetStringi at main+0xdb497c, through a table at +0x258), which no census of GOT loads sees, so a name left null crashed the first frame (strlen of NULL).
// They run with the host's FPCR, as the wrapped ones do: the driver may compile shader variants inside draws and dispatches that come this way (glDrawElementsInstanced,
// glDrawRangeElements, glDispatchCompute) and inside glProgramBinary. The entry keeps the caller's two stack slots at its own sp for dm_bigstack_enter (a 9th and 10th integer
// argument), sets FPCR 0 unless DM_VK_GUEST_FPCR=1 (vka_gl_fwd_fp), calls the function through the big host stack and puts the caller's FPCR back; x0 / d0-d3 come back untouched.
// A function with more than two stack-passed arguments cannot come this way (fwd_wide below)
#define NFWD 512
void *vka_gl_fwd[NFWD] __attribute__((visibility("hidden")));
int vka_gl_fwd_fp __attribute__((visibility("hidden")));   // 1: the stubs set the host's FPCR around the call (set before the first stub is handed out)
extern const char vka_gl_fwd_stubs[];   // 8 bytes a stub: mov x9, #k; b vka_gl_fwd_entry
__asm__(".text\n.p2align 2\n" PLAT_ASM_SYM(vka_gl_fwd_entry) ":\n"
        "    adrp x16, " PLAT_ASM_PAGE(vka_gl_fwd) "\n    add x16, x16, " PLAT_ASM_PAGEOFF(vka_gl_fwd) "\n    ldr x16, [x16, x9, lsl #3]\n"
        "    sub sp, sp, #48\n    stp x29, x30, [sp, #32]\n    add x29, sp, #32\n    str x19, [sp, #16]\n"
        "    ldp x9, x10, [sp, #48]\n    stp x9, x10, [sp, #0]\n"   // the caller's two stack slots, at the sp dm_bigstack_enter sees
        "    mrs x19, fpcr\n"
        "    adrp x9, " PLAT_ASM_PAGE(vka_gl_fwd_fp) "\n    add x9, x9, " PLAT_ASM_PAGEOFF(vka_gl_fwd_fp) "\n    ldr w9, [x9]\n"
        "    cbz w9, 1f\n    cbz x19, 1f\n    msr fpcr, xzr\n"
        "1:  bl " PLAT_ASM_SYM(dm_bigstack_enter) "\n"
        "    mrs x9, fpcr\n    cmp x9, x19\n    b.eq 2f\n    msr fpcr, x19\n"
        "2:  ldr x19, [sp, #16]\n    ldp x29, x30, [sp, #32]\n    add sp, sp, #48\n    ret\n"
        ".p2align 3\n.globl " PLAT_ASM_SYM(vka_gl_fwd_stubs) "\n" PLAT_ASM_HIDDEN " " PLAT_ASM_SYM(vka_gl_fwd_stubs) "\n" PLAT_ASM_SYM(vka_gl_fwd_stubs) ":\n"
        ".set vka_gl_fwd_k, 0\n.rept 512\n    mov x9, #vka_gl_fwd_k\n    b " PLAT_ASM_SYM(vka_gl_fwd_entry) "\n.set vka_gl_fwd_k, vka_gl_fwd_k + 1\n.endr\n");
// The OpenGL ES 3.2 functions and extensions with more than two stack-passed arguments, which the stub cannot carry (vka_glattr.h): the wrapped ones are served above, and reach
// this only when the system lacks them; the others get a null pointer   // PEANUTS: the table moved to vka_glattr.h, its wrapped names served by WIDE
static int fwd_wide(const char *name) { return vkg_wide_is_refused(name); }
static char g_fwd_name[NFWD][64]; static int g_nfwd;   // copies: a game may build the names it asks for in a buffer it reuses
static void *fwd_of(const char *name) {   // caller holds g_mu
    if (strlen(name) >= sizeof *g_fwd_name) { LOG("[RED] [gl] eglGetProcAddress(%.60s...): name too long to forward: a null pointer", name); return NULL; }
    for (int i = 0; i < g_nfwd; i++) if (!strcmp(g_fwd_name[i], name)) return (void *)(vka_gl_fwd_stubs + 8 * i);
    vka_gl_fwd_fp = !vka_fp_guest();   // (before any stub is handed out)
    if (vkg_wide_is_wrapped(name)) return NULL;   // PEANUTS: a wrapped wide name the system lacks (eglGetProcAddress)
    if (fwd_wide(name)) { LOG("[RED] [gl] eglGetProcAddress(%s): more than ten integer arguments, which the plain forward cannot carry: a null pointer", name); return NULL; }
    void *f = sym(name);
    if (!f) return NULL;
    if (g_nfwd == NFWD) { GRED("more than %d GL names forwarded as they are: %s gets a null pointer", NFWD, name); return NULL; }
    strcpy(g_fwd_name[g_nfwd], name); vka_gl_fwd[g_nfwd] = f;
    return (void *)(vka_gl_fwd_stubs + 8 * g_nfwd++);
}

// eglGetProcAddress: the GL names above from the host's import table, then the system's functions as they are; a name the system lacks gets a null pointer
HOOK(eglGetProcAddress, void *, const char *name) {
    static const hle_ent *sec; static unsigned long sz; static int asked, wrapped, plain, missing;
    if (!sec) sec = (const hle_ent *)plat_table("swhle", &sz);
    void *fn = NULL; int gl = name && name[0] == 'g' && name[1] == 'l';
    if (gl) for (unsigned long i = 0; sec && i < sz / sizeof *sec && !fn; i++) if (!strcmp(sec[i].name, name)) fn = sec[i].fn;
    pthread_mutex_lock(&g_mu);
    asked++;
    if (fn && vkg_wide_is_wrapped(name)) { FP_IN; if (!sym(name)) fn = NULL; FP_OUT; }   // PEANUTS: a wide wrapper serves only a name the system has (an extension's null pointer says it is absent)
    if (fn) wrapped++;
    else if (gl) { FP_IN; fn = fwd_of(name); FP_OUT; if (fn) plain++; else missing++; }
    if (asked % 128 == 0) GLOG("eglGetProcAddress: %d names asked: %d wrapped, %d forwarded as they are, %d the system's OpenGL ES lacks (null)", asked, wrapped, plain, missing);
    pthread_mutex_unlock(&g_mu);
    return fn;
}

// ---------- titles that draw their whole frame in GL: the window, and showing the frames ----------
// Everything above answers the GL of an NVN game in the middle of a Vulkan frame. A title that draws its whole frame
// with OpenGL and never calls NVN (Demon Throttle `01001DA015650000`, GameMaker Studio 2's runner; the other OpenGL
// rows of the games table) is answered for its EGL and GL exactly the same way, and lacks one thing: a window. Its
// calls never reach the Vulkan present, so the launcher's window is asked from there (nxhost_window_take_for_gl,
// vka_present.c: that surface and swapchain let go, the ANativeWindow comes here with a reference of ours — one
// buffer queue, one presenter); eglCreateWindowSurface below makes an EGL surface of it with the game's own
// configuration, and the game's own eglSwapBuffers shows the frames there: each is drawn in the window's own back
// buffer, at the size that queue really has, and swapped. Nothing is copied in between, and the game's eglQuerySurface
// answers that real size, which is what the game sizes its views by. Frames are counted through nxhost_present_note
// so the launcher's rates and frame-time graph work whatever drew them, and its overlay steps down while this
// presents (nxhost_overlay_state).
// The swap path is also where the frames are placed in time: a title whose engine steps once per swap runs at
// whatever rate its swaps happen at, and the panel's vsync is a grid of the panel's own rate — 60, 90, 120, 144,
// 165 Hz — while a Switch title's clock is the 60 Hz display it was made for; on a 120 Hz panel it runs at twice the
// speed it was made for (measured on the AYN Thor, 2026-11-28: "the game presents at 120.2 per second" with no
// eglSwapInterval call in the run). So the swaps are paced here: PEANUTS: DM_GL_FPS names the target (default 60,
// 0 = pace nothing). Where the target is a whole number of the panel's refreshes, the driver's own wait is asked and
// the panel paces; where it is not, the host's clock aims each frame at the panel's named composition slots
// (EGL_ANDROID_get_frame_timestamps), or at a grid of the host's own where the panel names none — the rate comes
// from the number of slots a frame steps over, so it holds whatever the panel's rate is. This window handover and
// pacing carried here from a standalone GL front (dm/gfx/gl/hle_gl_android.c), which competed with this file for the
// same EGL and GL names; there is now one answer for both kinds of title.
__attribute__((weak)) void dm_guest_frame_tick(void) {}   // hle_os.c provides the strong definition (DM_DETCLOCK deterministic guest clock); a no-op when graphics unit tests do not link the host
__attribute__((weak)) void peanuts_tick(void);            // dm/peanuts/peanuts.c: the frame-time ring, the graph's bars, the companion's tick; absent in a build without it

static struct ANativeWindow *g_win;   // the launcher's window, taken from the present path (one reference of ours)
static EGLSurface g_surf_game;        // the window surface the game holds: its swaps and queries name this one
static EGLSurface g_win_surf;         // what is really swapped: a window surface on the current window; NULL between losing one and taking the next
static EGLConfig g_win_cfg;           // the configuration the game asked its window surface for: what a replacement is made from
static int win_w, win_h;              // the size the surface really has, read back off it
static int win_turn;                  // unused: the window's turn is never taken into the queue (see take_window_at)

// The frames the panel actually showed, and when it showed them: described with the probes below (show_id_take,
// show_seen, show_report). Declared here because the window's life is what starts and stops following them.
#define SHOW_LAG 4                        // frames between queueing one and first asking for its times: the panel needs a few to scan one out
#define SHOW_RING 240                     // ids kept waiting: a frame the panel has not reached within seconds is forgotten
#define SHOW_GIVEUP 120                   // frames a display time may stay pending before it is given up on
#define SHOW_BUCKETS 80                   // 0.5 ms buckets up to 40 ms: fine enough to tell 8.33 ms from 8.44 ms apart
// Both timing probes keep their samples in these units: ten seconds of frames in 0.1 ms, so that p99 and p99.5 are
// more than the largest sample again (see pace_measure and show_report below).
#define PACE_WINDOW 600
#define PACE_UNIT 100000LL
static unsigned long long show_ring[SHOW_RING];
static unsigned show_pushed, show_wait;   // ids queued, and the oldest one still unanswered (both count swaps)
static long long show_last;               // the display start of the last frame we learned about
static int show_iv[PACE_WINDOW], show_n;  // the intervals between display starts
static int show_hist[SHOW_BUCKETS];
static int show_none;                     // a driver that never completes one frame's times is not asked again
static int show_shown;                    // frames whose display time did answer: none through a full ring says the probe is blind

static int g_ts_on;                       // that surface's frame timings are being collected, so the panel can be asked
static long long grid_int, grid_slot;     // the panel's period, and its next composition event, as it last answered
static long long grid_read;               // when that was answered
static long long aimed_slot, grid_acc;    // the slot the last frame was aimed at, and the fractional part of the walk along the grid
static int g_swap_interval = -1;          // the swap interval the driver was last asked for (-1: never asked); see set_swap_interval below
static int g_interval_refused;            // a number this driver refused (it is not asked again while the pacer wants it)
static int interval_said;                 // a refusal is said once, not per frame

static const char *gl_egl_err(void) {
    static const struct { unsigned v; const char *name; } names[] = {
        { EGL_SUCCESS, "no error" }, { EGL_BAD_DISPLAY, "EGL_BAD_DISPLAY" }, { EGL_NOT_INITIALIZED, "EGL_NOT_INITIALIZED" },
        { EGL_BAD_ACCESS, "EGL_BAD_ACCESS" }, { EGL_BAD_ALLOC, "EGL_BAD_ALLOC" }, { EGL_BAD_ATTRIBUTE, "EGL_BAD_ATTRIBUTE" },
        { EGL_BAD_CONFIG, "EGL_BAD_CONFIG" }, { EGL_BAD_CURRENT_SURFACE, "EGL_BAD_CURRENT_SURFACE" },
        { EGL_BAD_MATCH, "EGL_BAD_MATCH" }, { EGL_BAD_NATIVE_PIXMAP, "EGL_BAD_NATIVE_PIXMAP" },
        { EGL_BAD_NATIVE_WINDOW, "EGL_BAD_NATIVE_WINDOW" }, { EGL_BAD_PARAMETER, "EGL_BAD_PARAMETER" },
    };
    unsigned e = (unsigned)h_eglGetError();
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) if (names[i].v == e) return names[i].name;
    static char other[24];
    snprintf(other, sizeof other, "unknown 0x%x", e);
    return other;
}

// The buffer has to be the size the game draws at (1280x720 in Demon Throttle) and the game has to be told that
// same number, which is what its own eglQuerySurface answers come from. The queue does not hand that over for free:
// this launcher asks its apps for buffers turned to the panel's own orientation — the panel is portrait, this game
// draws landscape, and that is the same contract the Vulkan path follows with preTransform ("surface 0x2:
// pre-rotated" on its swapchain line). A size request is transposed under that hint, so asking for 1280x720 gets a
// 720x1280 queue, in which a landscape picture shows only its lower left, stretched to fill. So the buffer's
// transform is set to none before the size is asked for, and the size the surface really has is read back off it and
// logged: what the game draws, what the game is told, and what reaches the screen must be one size. With the
// transform left to the system it rotates the layer on the way out, which is what the Vulkan path calls
// DM_VK_PRETRANSFORM=0.
// The window surface stopped working (its swap failed): the launcher destroyed the surface it was made on, which is
// what a rotation or the app leaving and coming back does. Let go of the surface and of this file's reference of the
// window; the next frame asks again and gets the window the launcher has now.
static void drop_window(void) {
    // The game's context may still be bound to g_surf_game and its own calls may name it: the handle the game
    // holds is never destroyed under it. Its buffers go with the window anyway; the object is freed at the
    // display's end (a game that re-creates its EGL surface gets a fresh one from eglCreateWindowSurface).
    if (g_win_surf && g_win_surf != g_surf_game) {
        __typeof__(&eglDestroySurface) ds = (__typeof__(&eglDestroySurface))sym("eglDestroySurface");
        if (ds && g_dpy) ds(g_dpy, g_win_surf);
    }
    g_win_surf = NULL; win_w = win_h = 0;
    g_ts_on = 0; grid_int = grid_slot = grid_read = aimed_slot = grid_acc = 0;   // that surface was the one the panel's grid was read from
    show_pushed = show_wait = show_n = show_shown = 0; show_last = 0;
    memset(show_ring, 0, sizeof show_ring); memset(show_hist, 0, sizeof show_hist);   // and its frames were the ones being followed
    if (g_win) ANativeWindow_release(g_win);
    g_win = NULL;
}

// Take the launcher's window and make the game's window surface on it. `w`/`h` are what the game was drawing at
// (its largest viewport): only the fallback, used when this window's own shape cannot be read.
static int take_window_at(int w, int h, const EGLint *attr) {
    if (!(g_dpy && g_win_cfg)) return 0;
    if (g_win_surf) return 1;   // the buffer's size comes from the window, not from what the game asked: one surface, until it goes
    if (!g_win) {
        g_win = nxhost_window_take_for_gl();
        if (!g_win) { GRED("this process has no window: the game's frames have nothing to go to"); return 0; }
    }
    int ww = ANativeWindow_getWidth(g_win), wh = ANativeWindow_getHeight(g_win);
    int bw = 0, bh = 0;
    win_turn = 0;
    // What a Vulkan surface of this window would be sized and turned by — read here to say why the GL path does
    // not do the same. A GL title sizes its views by its own eglQuerySurface; a queue told about the panel's turn
    // answers that question in the panel's orientation (1080x1920 on this landscape game), and the game then draws
    // a picture that fits that answer while its engine keeps its landscape mode: measured 2026-11-28 on the AYN
    // Thor, a 1080x1920 buffer with ANativeWindow_setBuffersTransform(ROTATE_90) showed a piece of the game's
    // picture, rotated, over a black window. The window's own shape is the one that needs no turn of the game:
    // the buffers stay 1920x1080 exactly as the game reads them, and the panel's turn stays the compositor's —
    // the good runs of this same window did exactly that ("geomBufferTransform 7" on its layer). (The NDK's
    // ANativeWindow_setBuffersTransform resolves on this Android; it is deliberately not called.)
    int qw = 0, qh = 0, qturn = 0;
    nxhost_window_form_for_gl(g_win, &qw, &qh, &qturn);
    win_turn = qturn;   // for the run log only: what the window asks, which is not taken into the queue
    bw = ww > 0 ? ww : qw; bh = wh > 0 ? wh : qh;
    if (qturn) GLOG("this window asks its buffers turned %d degrees: the game's picture goes to the queue unturned, at the window's own %dx%d, because the game sizes its views by eglQuerySurface; the turn stays the compositor's",
                    qturn, bw, bh);
    if (bw <= 0 || bh <= 0) {
        bw = w; bh = h;
        GRED("this window's own size is unknown: the game's frames go to a %dx%d buffer, the size the game asked for", bw, bh);
    }
    if (ANativeWindow_setBuffersGeometry(g_win, bw, bh, WINDOW_FORMAT_RGBA_8888)) {
        GRED("the window would not take a %dx%d RGBA_8888 buffer: presenting nothing", bw, bh);
        return 0;
    }
    // A context only draws into a surface made from a compatible configuration. The game's context was made from
    // its own configuration, which is usually the one it asked this surface for; the context's own is tried too,
    // for a game that made them apart.
    EGLConfig cfgs_try[2] = { g_win_cfg, g_ctx_cfg };
    __typeof__(&eglCreateWindowSurface) mk = (__typeof__(&eglCreateWindowSurface))sym("eglCreateWindowSurface");
    if (!mk) { GRED("this EGL has no eglCreateWindowSurface: the game's frames have nowhere to go"); return 0; }
    EGLSurface s = EGL_NO_SURFACE; int from = 0;
    for (int c = 0; c < 2 && !s; c++) {
        if (!cfgs_try[c] || (c && cfgs_try[c] == cfgs_try[0])) continue;
        s = mk(g_dpy, cfgs_try[c], g_win, attr);
        if (!s) GLOG("no window surface from the %s configuration (eglGetError %s)", c ? "context's" : "game's", gl_egl_err());
        else from = c;
    }
    if (s == EGL_NO_SURFACE) { GRED("no EGL window surface on the launcher's window"); return 0; }
    // What the surface really is, read back rather than assumed: the game is told these numbers, and a queue that
    // answers a different size than the one asked for is the difference between the game's picture and a piece of it.
    int sw = 0, sh = 0;
    __typeof__(&eglQuerySurface) qs = (__typeof__(&eglQuerySurface))sym("eglQuerySurface");
    if (qs) { qs(g_dpy, s, EGL_WIDTH, &sw); qs(g_dpy, s, EGL_HEIGHT, &sh); }
    if (g_win_surf && g_win_surf != s) {
        __typeof__(&eglDestroySurface) ds = (__typeof__(&eglDestroySurface))sym("eglDestroySurface");
        if (ds) ds(g_dpy, g_win_surf);
    }
    g_win_surf = s; win_w = sw ? sw : bw; win_h = sh ? sh : bh;
    GLOG("the launcher's window is taken for the game's frames: an EGL surface of %dx%d (asked %dx%d for the game's %dx%d) on a %dx%d window that asks its buffers turned %d degrees, from the %s configuration",
         win_w, win_h, bw, bh, w, h, ww, wh, win_turn, from ? "context's" : "game's");
    if (win_w != bw || win_h != bh)
        GRED("this window answers %dx%d to a request for %dx%d: the picture has to be drawn into the size the queue really has", win_w, win_h, bw, bh);
    return 1;
}

// The frame, read back (DM_GL_SHOT = how many of the game's frames to write out as images): what the game's own
// GL commands really put on the GPU, beside what the panel shows. A present would copy this same image into the
// launcher's window; here it goes to a file, because the window is showing the frame already.
static void read_back_frame(int n) {
    __typeof__(&glReadPixels) gl_read = (__typeof__(&glReadPixels))sym("glReadPixels");
    __typeof__(&glBindFramebuffer) gl_bind = (__typeof__(&glBindFramebuffer))sym("glBindFramebuffer");
    __typeof__(&glCheckFramebufferStatus) gl_check = (__typeof__(&glCheckFramebufferStatus))sym("glCheckFramebufferStatus");
    __typeof__(&glGetError) gl_error = (__typeof__(&glGetError))sym("glGetError");
    if (!gl_read) { GRED("this driver has no glReadPixels: nothing can be read back"); return; }
    // The game's own target if it has one — that is where it drew — and its viewport size, capped to the surface
    // it draws into: the window's once the launcher's window is taken.
    int w = win_w, h = win_h;
    if (!w || !h) return;
    if (g_vp[2] > 0 && g_vp[2] < w) w = g_vp[2];
    if (g_vp[3] > 0 && g_vp[3] < h) h = g_vp[3];
    if (g_draw_fb && gl_bind) gl_bind(GL_FRAMEBUFFER, g_draw_fb);
    int complete = gl_check ? (int)gl_check(GL_FRAMEBUFFER) : 0;
    unsigned char *px = malloc((size_t)w * (size_t)h * 4);
    if (!px) return;
    gl_read(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    unsigned err = gl_error ? (unsigned)gl_error() : 0;
    int lit = 0, x0 = w, x1 = -1, y0 = h, y1 = -1;
    unsigned col[4] = {0, 0, 0, 0};
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const unsigned char *p = px + ((size_t)y * w + x) * 4;
            if (!p[0] && !p[1] && !p[2] && !p[3]) continue;
            lit++;
            if (x < x0) x0 = x; if (x > x1) x1 = x;
            if (y < y0) y0 = y; if (y > y1) y1 = y;
            if (lit == 1 || lit == 1000) { col[0] = p[0]; col[1] = p[1]; col[2] = p[2]; col[3] = p[3]; }
        }
    GLOG("frame %d read back from %s at %dx%d: %s, %d of %d pixels are not black%s", n,
         g_draw_fb ? "the game's own framebuffer" : "the default framebuffer", w, h,
         complete == GL_FRAMEBUFFER_COMPLETE ? "complete" : "not framebuffer-complete",
         lit, w * h, err ? "" : ", the driver reports no GL error");
    if (lit) GLOG("  its bounds %d,%d..%d,%d, the first lit pixel rgba %u %u %u %u", x0, y0, x1, y1, col[0], col[1], col[2], col[3]);
    if (err) GRED("the driver reported GL error %#x while reading the frame back", err);
    const char *dir = getenv("TMPDIR");
    if (lit && dir && *dir) {   // the app's cache folder: a picture of what the game drew, to look at on the PC
        char path[512];
        snprintf(path, sizeof path, "%s/gl-frame-%d.ppm", dir, n);
        FILE *f = fopen(path, "wb");
        if (f) {
            fprintf(f, "P6\n%d %d\n255\n", w, h);
            for (int y = h - 1; y >= 0; y--)   // GL's origin is lower left, an image's is upper left
                for (int x = 0; x < w; x++) {
                    const unsigned char *p = px + ((size_t)y * w + x) * 4;
                    fputc(p[0], f); fputc(p[1], f); fputc(p[2], f);
                }
            fclose(f);
            GLOG("  written to %s", path);
        } else
            GRED("%s: %s", path, strerror(errno));
    }
    free(px);
    if (g_draw_fb && gl_bind) gl_bind(GL_FRAMEBUFFER, 0);
}

// ---------- is the picture new on every swap? (DM_GL_MOTION) ----------
// Flat frame times only say a buffer was handed over on time; they say nothing about whether anything new was in
// it. A title that animates 30 times a second while swapping 60 (a room at speed 30, or an animation stepped on a
// timer) shows every picture twice: the graph reads a clean 16.6 ms and the eye sees 30. That cannot be told apart
// from a pacing fault without looking at the pixels, so this does: read thin bands of what is about to be shown and
// count the swaps whose picture is byte-identical to the one before. A diagnostic only — reading a window's back
// buffer costs milliseconds on this driver, so it is not run together with the frame-time window below.
#define MOTION_BANDS 3        // bands across the picture's height: one may sit on a still part of the screen
#define MOTION_BAND_H 16      // rows per band
#define MOTION_WINDOW 120     // swaps per report
static int g_motion;          // PEANUTS: DM_GL_MOTION = watch the picture, not only the clock
static unsigned char *motion_px;                              // one band, read again for the next
static unsigned long long motion_now[MOTION_BANDS], motion_last[MOTION_BANDS];
static int motion_n, motion_same, motion_run, motion_worst, motion_new[MOTION_BANDS];

static void motion_probe(void) {
    __typeof__(&glReadPixels) gl_read = (__typeof__(&glReadPixels))sym("glReadPixels");
    if (!gl_read || !g_win_surf || win_w <= 0 || win_h < MOTION_BAND_H) return;
    if (!motion_px) motion_px = malloc((size_t)win_w * MOTION_BAND_H * 4);
    if (!motion_px) return;
    for (int b = 0; b < MOTION_BANDS; b++) {
        int y = (win_h * (2 * b + 1)) / (2 * MOTION_BANDS) - MOTION_BAND_H / 2;
        if (y < 0) y = 0;
        if (y + MOTION_BAND_H > win_h) y = win_h - MOTION_BAND_H;
        gl_read(0, y, win_w, MOTION_BAND_H, GL_RGBA, GL_UNSIGNED_BYTE, motion_px);
        unsigned long long h = 1469598103934665603ULL;   // FNV-1a: "the same bytes" against "different bytes" is all this needs
        size_t n = (size_t)win_w * MOTION_BAND_H * 4;
        for (size_t i = 0; i < n; i += 2) h = (h ^ motion_px[i]) * 1099511628211ULL;   // every other byte: RGB is 3 bytes, and this halves the work
        motion_now[b] = h;
    }
    if (motion_n) {
        int changed = 0;
        for (int b = 0; b < MOTION_BANDS; b++)
            if (motion_now[b] != motion_last[b]) { changed = 1; motion_new[b]++; }
        if (!changed) { motion_same++; if (++motion_run > motion_worst) motion_worst = motion_run; }
        else motion_run = 1;
    }
    for (int b = 0; b < MOTION_BANDS; b++) motion_last[b] = motion_now[b];
    if (++motion_n >= MOTION_WINDOW) {
        GLOG("the picture across %d swaps: it was byte-identical to the one before on %d of them, the longest run of one picture %d frames, the bands changing on %d, %d and %d of them "
             "(a game that animates on every swap shows none of this; one that animates 30 times a second while swapping 60 shows runs of 2)",
             motion_n, motion_same, motion_worst, motion_new[0], motion_new[1], motion_new[2]);
        motion_n = motion_same = motion_worst = motion_run = 0;
        memset(motion_new, 0, sizeof motion_new);
    }
}

// A GL title whose engine advances the game one step per swap runs at whatever rate its swaps happen at. The panel's
// vsync is no answer: it is a grid of the panel's own rate — 60, 90, 120, 144, 165 Hz — and a Switch title's clock
// is the 60 Hz display it was made for; on a 120 Hz panel it runs at twice the speed (measured on the AYN Thor,
// 2026-11-28: "the game presents at 120.2 per second" with no swap-interval ask in the run, and the window's own
// ask of the system for 60 did not move this panel). So the swap path paces, and aims each frame at one of the
// panel's composition slots where the driver will name them (the panel's grid below) or at a grid of its own on
// CLOCK_MONOTONIC where it will not: the game's rate then comes from the number of slots a frame steps over or from
// that grid's period, so a target rate is held whatever the panel's rate is, and the frames land on the panel's own
// boundaries rather than drifting across them. Either way the driver's vsync wait is turned off first by asking its
// swap interval for 0 (through the libEGL handle itself: eglGetProcAddress answers no core EGL name, which is why
// the first attempt at this did nothing — it resolved to NULL and stayed quiet). A game that draws slower than the
// target reaches slots that have already passed and waits for nothing: the pacer only ever removes time, never adds
// a stall. A long gap (a load, a pause, the launcher resumed) takes the next slot instead of firing the catch-up all
// at once.
// What a frame's timing is made of, kept apart: this file's sleep to the deadline (which can wake late), the
// driver's swap (which can still wait for the panel), and the game's own work (a frame that reaches the deadline
// already late waits for nothing). Only the first two are ours to fix, so pace_swap leaves word about them here
// and the present measures the rest (pace_measure).
static long long g_pace_late;    // ns the last deadline sleep woke after its deadline; 0 = it did not sleep
static int g_pace_late_frames;   // frames in this window that woke late at all
static int g_pace_missed;        // frames that were already past their deadline: the game's work, not the pacer's

static long long mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

// PEANUTS: DM_GL_FPS names the target rate (0 = pace nothing, leave the game and the panel to each other).
static int fps_target(void) {
    static int target = -1;
    if (target < 0) target = getenv("DM_GL_FPS") ? atoi(getenv("DM_GL_FPS")) : 60;
    return target;
}

// ---------- the panel's composition grid ----------
// A frame only looks smooth when the panel shows it at one of its own boundaries. Pacing the swaps by wall clock
// cannot do that, however exactly it holds the average: the two grids drift against each other and a frame that
// arrives a fraction of a millisecond after the compositor latched misses its slot and waits for the next one.
// Measured on the AYN Thor (2026-11-28, Demon Throttle, title screen): the frame times were flat —
// "p50 16.6 ms, p95 16.6 ms ... the deadline sleep woke late 0 times ... the game was past its deadline on 1 of
// 120 frames" — and the picture still did not look smooth, with the swap itself sometimes waiting 7-10 ms for a
// free buffer. A 16.667 ms grid against a 120 Hz panel (8.33 ms, a slot every 16.67) slips by 0.07 ms a frame, so
// about every 120 frames one misses its slot: a hitch twice a second, which is what was felt.
// The driver can name the grid: EGL_ANDROID_get_frame_timestamps (advertised by this driver) answers, for a window
// surface that asks for its timings, EGL_COMPOSITE_INTERVAL_ANDROID (the time between the compositor's composition
// events, the panel's period) and EGL_COMPOSITE_DEADLINE_ANDROID (the next such event). Both are on
// CLOCK_MONOTONIC, the same clock the pacer uses, so the frames can be aimed at the slots instead of at a grid of
// our own: nothing drifts, and the game's rate comes from how many slots a frame steps over. Where the target is a
// whole share of the panel's rate (60 on a 120 or 180 Hz panel) every frame steps the same number and the intervals
// are exact; where it is not (60 on 144 Hz) the walk steps 2, 2, 3 slots and averages the target — the intervals
// then alternate, and no pacer can do better without drawing frames the game never drew.
#define TS_COMPOSITE_DEADLINE EGL_COMPOSITE_DEADLINE_ANDROID    // the next composition event, absolute
#define TS_COMPOSITE_INTERVAL EGL_COMPOSITE_INTERVAL_ANDROID    // the panel's period

// This surface's timings are only collected when it asks for them (the extension's default is off), and only for a
// window surface. Without this the panel's timing calls answer EGL_BAD_SURFACE.
static void ask_panel_timings(void) {
    __typeof__(&eglSurfaceAttrib) attrib = (__typeof__(&eglSurfaceAttrib))sym("eglSurfaceAttrib");   // core EGL: eglGetProcAddress answers no core name
    if (!attrib || !g_dpy || !g_win_surf) return;
    if (attrib(g_dpy, g_win_surf, EGL_TIMESTAMPS_ANDROID, EGL_TRUE)) g_ts_on = 1;
    else GRED("this driver would not turn on the window surface's frame timings (eglGetError %s): the game's frames cannot be aimed at the panel's composition slots", gl_egl_err());
}

// The panel's grid: 1 when grid_int and grid_slot hold it. Asked twice a second — enough to follow a panel that
// changes its rate, cheap enough not to be a call per frame; between the answers the grid is walked forward.
static int panel_grid(void) {
    static int (*get_timing)(EGLDisplay, EGLSurface, int, const EGLint *, int64_t *);
    static int looked;
    long long now = mono_ns();
    if (!g_ts_on || !g_win_surf || !g_dpy) return 0;
    if (grid_int > 0 && now - grid_read < 500000000LL) return 1;
    if (!get_timing) {
        if (looked++) return 0;
        get_timing = (int (*)(EGLDisplay, EGLSurface, int, const EGLint *, int64_t *))sym("eglGetCompositorTimingANDROID");
        if (!get_timing) {
            GRED("this driver advertises EGL_ANDROID_get_frame_timestamps but does not answer eglGetCompositorTimingANDROID: the game's frames stay on the host clock's grid");
            return 0;
        }
    }
    EGLint names[2] = { TS_COMPOSITE_INTERVAL, TS_COMPOSITE_DEADLINE };
    int64_t v[2] = { 0, 0 };
    if (!get_timing(g_dpy, g_win_surf, 2, names, v) || v[0] <= 0 || v[1] <= 0) {   // 0, EGL_TIMESTAMP_PENDING (-2) or EGL_TIMESTAMP_INVALID (-1): no answer
        if (grid_int > 0) GRED("the panel's composition timing stopped: the game's frames go back to the host clock's grid");
        grid_int = aimed_slot = grid_acc = 0;
        return 0;
    }
    long long was = grid_int;
    int changed = !was || v[0] > was * 5 / 4 || v[0] < was * 3 / 4;   // more than a quarter of a frame's difference: worth saying
    grid_int = (long long)v[0]; grid_slot = (long long)v[1]; grid_read = now;
    if (changed) {
        int target = fps_target(), period = target > 0 ? 1000000000 / target : 0;
        int slots = period > 0 ? (int)((double)period / (double)grid_int + 0.5) : 0;
        if (slots < 1) slots = 1;
        long long held = (long long)slots * grid_int;   // what a frame that steps that many slots takes
        GLOG("the panel composes a frame every %d.%d ms (%d.%d Hz) and the next one begins in %d ms: a game frame is aimed every %d of its slots, which holds %d.%d frames a second",
             (int)(grid_int / 1000000), (int)(grid_int / 100000) % 10, (int)(1000000000LL / grid_int), (int)(10000000000LL / grid_int) % 10,
             (int)((v[1] - now) / 1000000), slots, (int)(1000000000LL / held), (int)(10000000000LL / held) % 10);
    }
    return 1;
}

// The first panel slot at or after `when`, walking the grid forward from the composition event the panel just named.
static long long slot_at_or_after(long long when) {
    long long n = (when - grid_slot + grid_int - 1) / grid_int;
    if (n < 0) n = 0;   // the event the panel named is already the next one in the future
    return grid_slot + n * grid_int;
}

// When to hand this frame over: the panel slot the frame is aimed at, minus the time it takes to get the buffer
// into the queue before the composition of that slot begins. The slot is found by walking whole panel periods from
// the slot of the last frame, so the frames stay on the panel's boundaries and cannot drift against it; the
// fractional part of the walk is kept in integers (grid_acc), so no rounding error accumulates either.
static long long panel_aim(long long now, long long period) {
    long long margin = grid_int / 4;   // queue it a quarter of a panel period early: enough for the swap call itself, not so early that a slower frame wastes a slot
    if (margin > 4000000) margin = 4000000;
    if (margin < 500000) margin = 500000;
    if (aimed_slot && grid_slot > aimed_slot) {   // the panel's phase moved out from under the grid we are walking (its rate or mode changed): start again from its answer
        long long drift = (grid_slot - aimed_slot) % grid_int;
        if (drift > grid_int / 2 || drift < -grid_int / 2) aimed_slot = 0;
    }
    if (!aimed_slot) {
        aimed_slot = slot_at_or_after(now + margin);
        grid_acc = 0;
    } else {
        grid_acc += period;
        long long step = grid_acc / grid_int;
        grid_acc -= step * grid_int;
        if (step < 1) step = 1;   // never two frames aimed at one composition: a panel slower than the target shows what it can
        aimed_slot += step * grid_int;
        if (aimed_slot - margin < now) aimed_slot = slot_at_or_after(now + margin);   // the game is past its slot: take the next one, do not fire the missed frames at once
    }
    return aimed_slot - margin;
}

// Whole refreshes of the panel per game frame, 0 when the target is not a whole number of them: the same fit
// vka_panel.h uses (vkpanel_fit) — the nearest whole number of refreshes when that is within 2 % of the period
// asked for, nothing otherwise (60 on a 120 or 180 Hz panel: 2 and 3 refreshes; 60 on 90 or 144: none).
static int panel_hold(void) {
    int target = fps_target();
    if (!target || grid_int <= 0) return 0;
    long long period = 1000000000LL / target, n = (period + grid_int / 2) / grid_int;
    if (n < 1) return 0;
    long long d = n * grid_int - period;
    if (d < 0) d = -d;
    return d * 100 <= period ? (int)n : 0;
}

// The driver's own vsync wait, asked in whole refreshes, is what paces the frames where that is possible. This
// matters more than it looks: EGL's default swap interval is 1, so before anything was asked the game's swaps *were*
// locked to the panel — which is why it ran at 120.2 frames a second on a 120 Hz panel. Freeing that lock
// (interval 0) and holding the rate by host clock fixed the speed but threw the phase away: the compositor then
// picks our buffers up at whatever point of its own grid it is at, and one frame in a hundred misses its
// composition. Aiming the host grid at the panel's named slots cannot repair that either, because the period the
// compositor names is not the period the panel runs at: it answers 8333333 ns (120.000 Hz) here while vka_panel.h
// measured this same AYN Thor's 120 Hz mode at 118.52 Hz and its 60 Hz mode at 59.83 Hz from real present times —
// against the real grid a "120.000 Hz" aim slips about 6 ms a second, a missed composition once or twice a second,
// which is exactly the judder that stayed. A wait the driver takes itself cannot land between two boundaries and
// its period is whatever the panel really runs at, so where the target is a whole share of the panel the host adds
// no clock at all. Where it is not (60 on 90 or 144 Hz) no whole number of refreshes gives the target, and the host
// clock paces those frames with the aim above as the best that remains; which of the two is in use is said once.
static void set_swap_interval(int n, int target) {
    __typeof__(&eglSwapInterval) set_interval = (__typeof__(&eglSwapInterval))sym("eglSwapInterval");   // core EGL: eglGetProcAddress answers no core name
    if (!set_interval) { GRED("this host cannot ask the driver for a swap interval: the game's frames follow whatever the panel does"); return; }
    if (!g_dpy || g_swap_interval == n || n == g_interval_refused) return;
    if (!set_interval(g_dpy, n)) {
        g_interval_refused = n;   // remembered: this driver is not asked again for that number while the pacer wants it (an Android EGL clamps the interval to 1: Adreno refuses 2 with EGL_BAD_PARAMETER, measured 2026-11-28)
        if (!interval_said++) GRED("the driver would not take a swap interval of %d (eglGetError %s): the frames fall back to the host's clock", n, gl_egl_err());
        return;
    }
    g_swap_interval = n;
    if (n >= 1) GLOG("the game's frames are paced by the panel: the driver waits %d of its refreshes per frame, which holds the game near %d frames a second; the host adds no clock", n, target);
    else GLOG("the game's frames are freed from the panel's vsync and paced by the host at %d a second: the panel's named slots where it names them, its own clock otherwise", target);
}

// Where the host aims a frame at a panel slot, it also names that slot to the panel: eglSetPresentationTimeANDROID,
// the write side of the same extension (EGL_ANDROID_get_frame_timestamps). The compositor then takes the buffer at
// the first composition at or after that moment — the aim stops depending on the host waking at exactly the right
// time and becomes the compositor's job. Whether this driver answers the ask, the run says: asked once to find out,
// and said once either way. `when` uses the same clock as the panel's own timing answers (CLOCK_MONOTONIC: the aim
// above already walks the slots eglGetCompositorTimingANDROID names on it); 0 means "as soon as you can", back to
// plain queueing — asked for when the panel itself holds the frames, so a named time from an earlier mode cannot
// outlive it.
static void ask_present_time(long long when) {
    static int (*set_time)(EGLDisplay, EGLSurface, int64_t);
    static int looked, refused, named, said;
    if (refused || !g_dpy || !g_win_surf || (!when && !named)) return;
    if (!set_time) {
        if (looked++) return;
        set_time = (int (*)(EGLDisplay, EGLSurface, int64_t))sym("eglSetPresentationTimeANDROID");   // the dlsym-first route of sym(): this driver's eglGetProcAddress does not answer this name (measured 2026-11-28)
        if (!set_time) {
            refused = 1;
            GRED("this driver does not answer eglSetPresentationTimeANDROID: the frames reach the panel when the host wakes, not at the slot it aims at");
            return;
        }
    }
    if (!set_time(g_dpy, g_win_surf, (int64_t)when)) {
        refused = 1;
        GRED("this driver would not take a display time for the frame (eglGetError %s): the frames reach the panel when the host wakes, not at the slot it aims at", gl_egl_err());
        return;
    }
    named = when != 0;
    if (when && !said++) GLOG("each frame asks the panel to show it at the slot it is aimed at (eglSetPresentationTimeANDROID)");
}

static void pace_swap(void) {
    static long long next_due;   // CLOCK_MONOTONIC ns of the next swap, an absolute grid of our own: the fallback when the panel's is not known
    int target = fps_target();
    if (!target) return;
    long long period = 1000000000LL / target;
    long long now = mono_ns();
    int have_grid = panel_grid();
    int n = have_grid ? panel_hold() : 0;
    if (n >= 1 && g_interval_refused != n) {
        set_swap_interval(n, target);   // the panel's wait is the pacer where the driver takes it: a wait the driver takes cannot land off its own grid
        if (g_swap_interval == n) {
            next_due = 0;             // the host grid starts afresh if it is needed again
            ask_present_time(0);      // and no display time of ours is left standing: the driver's own wait is the pace
            return;
        }
        // not taken (an Android EGL clamps the interval to 1): fall through to the host's clock, which is what the rest of this fn does
    }
    set_swap_interval(0, target);
    long long due;
    if (have_grid) {
        due = panel_aim(now, period);   // the panel's grid, aimed at: better than a grid of our own even when it is not a whole share of the target
        ask_present_time(aimed_slot);   // and the slot named to the panel: the latch is then the compositor's, not a wake we hope is exact
        next_due = 0;                   // the panel is the clock now; the host grid starts afresh if it is needed again
    } else {
        if (!next_due || now - next_due > 4 * period) next_due = now;   // first frame, or a gap longer than it can catch up on
        due = next_due;
        next_due = (next_due < now ? now : next_due) + period;
    }
    if (now < due) {
        struct timespec abs = { (time_t)(due / 1000000000LL), (long)(due % 1000000000LL) };
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &abs, NULL);
        long long woke = (g_pace_late = mono_ns() - due);   // the scheduler's share of the frame's lateness
        if (woke > 1000000) g_pace_late_frames++;           // 1 ms: worth counting
    } else {
        g_pace_missed++;
        g_pace_late = 0;
    }
}

// The shape of the frame intervals, not only their average: a game can present at exactly 60.0 a second and still
// look wrong, because half the frames go to the panel 8 ms apart and the other half 25 ms apart. The launcher's
// graph shows that to the eye but says nothing about the cause, so the present keeps, for each window, the
// interval between swaps, what the driver's swap itself cost, and what pace_swap reports for its sleep, and names
// the shape when it is not flat: p50/p95/max and the two counts say whether the panel is re-sampling our
// free-running frames (a steady 2-refresh beat: p50 near the target, p95 near 1.6 times it, the swap's own time
// small), whether the scheduler wakes us late, or whether the game's own work passes the deadline
// (2026-11-28, Demon Throttle: "the frame pacing is not a smooth 60 even at the title screen").
static int pace_iv[PACE_WINDOW], pace_wait[PACE_WINDOW], pace_wake[PACE_WINDOW];
static int pace_n;

static void pace_measure(long long interval_ns, long long swap_ns, long long woke_ns) {
    if (pace_n < PACE_WINDOW) {
        long long v = interval_ns / PACE_UNIT, w = swap_ns / PACE_UNIT, k = woke_ns / PACE_UNIT;
        pace_iv[pace_n] = (int)(v > 65000 ? 65000 : v);       // 6.5 s: a load or a pause, not a frame
        pace_wait[pace_n] = (int)(w > 65000 ? 65000 : w);
        pace_wake[pace_n] = (int)(k > 65000 ? 65000 : k);
        pace_n++;
    }
}

static int cmp_int(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

// A window's percentiles in one sort: the sorted copy stands until the next window is asked for, and pace_at
// indexes it at p in tenths of a percent (500 = p50, 990 = p99, 995 = p99.5, 1000 or more = the largest).
static int *pace_sorted(int *v, int n) {
    static int tmp[PACE_WINDOW];
    if (n <= 0) return NULL;
    memcpy(tmp, v, (size_t)n * sizeof *tmp);
    qsort(tmp, (size_t)n, sizeof *tmp, cmp_int);
    return tmp;
}
static int pace_at(const int *s, int n, int p) { return !s || n <= 0 ? 0 : s[p >= 1000 ? n - 1 : n * p / 1000]; }

// One line per window when the intervals are not flat: what the frame times look like, and which of the three
// parts of the frame owns the difference. Nothing when they are: the rate line already says the average.
static void pace_report(int target_fps) {
    if (!pace_n || target_fps <= 0) { pace_n = 0; return; }
    int period = (int)(1000000000LL / target_fps / PACE_UNIT);
    const int *iv = pace_sorted(pace_iv, pace_n), *wait = pace_sorted(pace_wait, pace_n), *wake = pace_sorted(pace_wake, pace_n);
    int p50 = pace_at(iv, pace_n, 500), p95 = pace_at(iv, pace_n, 950), p99 = pace_at(iv, pace_n, 990);
    int p995 = pace_at(iv, pace_n, 995), pmax = pace_at(iv, pace_n, 1000);
    int flat = p99 <= period + period / 4;   // nine frames in ten within a quarter period of the target: nothing to say
    if (flat && !g_pace_late_frames && !g_pace_missed) { pace_n = 0; return; }
    char grid[160];
    if (grid_int > 0) {
        int slots = (int)((double)(1000000000 / target_fps) / (double)grid_int + 0.5);
        if (slots < 1) slots = 1;
        snprintf(grid, sizeof grid, "the panel names its interval as %d.%d ms and a game frame every %d of them",
                 (int)(grid_int / 1000000), (int)(grid_int / 100000) % 10, slots);
    } else snprintf(grid, sizeof grid, "the panel named no grid: the host clock paced these frames");
    GLOG("%d frame times: p50 %d.%d ms, p95 %d.%d, p99 %d.%d, p99.5 %d.%d, max %d.%d ms (the target is %d.%d ms)"
         " | the swap itself p50 %d.%d max %d.%d ms | the deadline sleep woke late %d times, worst %d.%d ms"
         " | the game was past its deadline on %d of %d frames | %s",
         pace_n, p50 / 10, p50 % 10, p95 / 10, p95 % 10, p99 / 10, p99 % 10, p995 / 10, p995 % 10,
         pmax / 10, pmax % 10, period / 10, period % 10,
         pace_at(wait, pace_n, 500) / 10, pace_at(wait, pace_n, 500) % 10, pace_at(wait, pace_n, 1000) / 10, pace_at(wait, pace_n, 1000) % 10,
         g_pace_late_frames, pace_at(wake, pace_n, 1000) / 10, pace_at(wake, pace_n, 1000) % 10, g_pace_missed, pace_n, grid);
    pace_n = 0;
    g_pace_late_frames = g_pace_missed = 0;
}

// ---------- what the panel showed, and when ----------
// The numbers above say when this process handed a buffer over. Whether the picture was on the screen evenly is a
// different question, and the only one anyone can see: the compositor latches a frame at one of its own boundaries,
// so a frame that arrives a moment after one boundary is shown at the next, and a grid of ours drifts across the
// panel's real one even while our own intervals stay flat. EGL_ANDROID_get_frame_timestamps answers the moment each
// of our frames started scanning out (EGL_DISPLAY_PRESENT_TIME_ANDROID), for the frame id eglGetNextFrameIdANDROID
// names before the swap. The intervals between those moments are the picture's real cadence.
// PEANUTS: nothing here assumes a refresh period. The figure the compositor names for its interval and the period
// the panel really runs at are not the same on this device: vka_panel.h measured an AYN Thor's 60 Hz mode at 59.83 Hz
// and its 120 Hz mode at 118.52 Hz from real present timestamps, and eglGetCompositorTimingANDROID names this one's
// composition interval as exactly 8333333 ns (120.00 Hz, 2026-11-28). So the intervals are only counted into
// buckets: whatever values they pile onto are the panel's own grid, and the gaps between those values are its period.
static void show_report(void);

static unsigned long long show_id_take(void) {
    static unsigned long long (*next_id)(EGLDisplay, EGLSurface, uint64_t *);
    if (!next_id) {
        if (show_none) return 0;
        next_id = (unsigned long long (*)(EGLDisplay, EGLSurface, uint64_t *))sym("eglGetNextFrameIdANDROID");
        if (!next_id) {
            show_none = 1;
            GRED("this driver does not answer eglGetNextFrameIdANDROID: what the panel showed, and when, cannot be measured");
            return 0;
        }
    }
    uint64_t id = 0;
    if (!next_id(g_dpy, g_win_surf, &id)) {
        static int said_once;
        if (!said_once++) GRED("the driver would not name this surface's next frame (eglGetError %s)", gl_egl_err());
        return 0;
    }
    return id;
}

// Called after the swap, with the id that swap was given: keeps the ids and asks about the oldest frame still
// waiting, one question per swap, until it answers or is given up on. The first version asked each frame once,
// SHOW_LAG swaps after queueing it, and every answer was pending: EGL_TIMESTAMP_PENDING is not a refusal, it says
// "not yet" — a panel still scanning a queue cannot have reached the frames in it. Measured 2026-11-28 on the
// AYN Thor: 11400 asks, none completed, because each was made once and never again. A pending frame is therefore
// asked again every swap; asking the oldest first keeps the samples in queue order, so a completed stretch is a
// run of consecutive frames rather than holes.
static void show_seen(unsigned long long id) {
    static int (*get_ts)(EGLDisplay, EGLSurface, uint64_t, int, const EGLint *, int64_t *);
    if (!id || show_none) return;
    if (!get_ts) {
        get_ts = (int (*)(EGLDisplay, EGLSurface, uint64_t, int, const EGLint *, int64_t *))sym("eglGetFrameTimestampsANDROID");
        if (!get_ts) {
            show_none = 1;
            GRED("this driver does not answer eglGetFrameTimestampsANDROID: what the panel showed, and when, cannot be measured");
            return;
        }
    }
    show_ring[show_pushed % SHOW_RING] = id;
    show_pushed++;
    if (show_pushed - show_wait > SHOW_RING) show_wait = show_pushed - SHOW_RING;   // the driver has forgotten even the oldest: drop it
    if (show_pushed - show_wait < SHOW_LAG) return;   // the panel needs a few swaps to scan one out: no question yet
    unsigned long long ask = show_ring[show_wait % SHOW_RING];
    EGLint name = EGL_DISPLAY_PRESENT_TIME_ANDROID;
    int64_t v = 0;
    if (!get_ts(g_dpy, g_win_surf, ask, 1, &name, &v)) {   // EGL_BAD_ACCESS: that frame's history is gone. Ask about the next
        show_wait++;
        return;
    }
    if (v == -1) { show_wait++; return; }                    // EGL_TIMESTAMP_INVALID: that event will not happen for this frame
    if (v == -2) {                                           // still pending: ask it again on a later swap, until it is old enough to give up on
        if (show_pushed - show_wait > SHOW_LAG + SHOW_GIVEUP) {
            show_wait++;
            if (!show_shown) show_none = 1;   // not one answer through a whole ring: the probe is blind on this driver, stop asking
            if (show_none) GRED("the panel's display times never answer: its real cadence cannot be measured");
        }
        return;
    }
    show_wait++;
    show_shown++;
    if (show_last && v > show_last) {
        long long d = v - show_last;
        if (d > 1000000 && d < (long long)SHOW_BUCKETS * 500000) {   // under 1 ms is not a frame; past 40 ms is a pause, not a frame
            if (show_n < PACE_WINDOW) show_iv[show_n++] = (int)(d / PACE_UNIT);
            show_hist[(int)(d / 500000)]++;
        }
    }
    show_last = v;
    if (show_n >= PACE_WINDOW) show_report();
}

// The panel's real cadence, said every window whether or not it is clean: this is the cadence the eye sees, and the
// buckets show the grid the frames actually land on. The values that appear are the panel's own; nothing was assumed.
static void show_report(void) {
    const int *s = pace_sorted(show_iv, show_n);
    char buckets[160] = "";
    int top[3] = { -1, -1, -1 }, at = 0;
    for (int b = 0; b < SHOW_BUCKETS; b++) {
        if (!show_hist[b]) continue;
        int pos = 0;
        while (pos < at && top[pos] >= 0 && show_hist[top[pos]] >= show_hist[b]) pos++;
        if (at < 3) { for (int k = 3; k > pos + 1; k--) top[k - 1] = top[k - 2]; top[pos] = b; at++; }
        else if (pos < 3) { for (int k = 2; k > pos; k--) top[k] = top[k - 1]; top[pos] = b; }
    }
    for (int i = 0; i < at; i++)
        snprintf(buckets + strlen(buckets), sizeof buckets - strlen(buckets), "%s%d.%d ms on %d frames", i ? ", " : "",
                 top[i] / 2, (top[i] % 2) * 5, show_hist[top[i]]);
    GLOG("%d frames as the panel showed them: p50 %d.%d ms, p95 %d.%d, p99 %d.%d, p99.5 %d.%d, max %d.%d ms | the intervals it used: %s",
         show_n, pace_at(s, show_n, 500) / 10, pace_at(s, show_n, 500) % 10,
         pace_at(s, show_n, 950) / 10, pace_at(s, show_n, 950) % 10,
         pace_at(s, show_n, 990) / 10, pace_at(s, show_n, 990) % 10,
         pace_at(s, show_n, 995) / 10, pace_at(s, show_n, 995) % 10,
         pace_at(s, show_n, 1000) / 10, pace_at(s, show_n, 1000) % 10, buckets[0] ? buckets : "none");
    show_n = 0;
    memset(show_hist, 0, sizeof show_hist);
}

// The panel's rate is not the game's rate: the window can ask the system for the frame rate its content has
// (ANativeWindow_setFrameRate, in libnativewindow, API 30 — not linked, the same route vka_present.c's frame_rate()
// takes). A GL title that never asks for a swap interval draws one frame per refresh, so on a panel set to 120 Hz it
// runs at twice the speed it was made for (measured on the AYN Thor, 2026-11-28: "the game presents at 120.0 per
// second" with no eglSwapInterval call in the run). A Switch title's own target is the 60 Hz its display ran at, so
// a game that free-runs at the panel's rate is asked of the system at that target; a game that paces itself lower
// than the panel is asked at what it actually uses.
static void vote_frame_rate(int measured) {
    static int asked;
    int target = fps_target();
    if (!target) return;
    int want = measured;
    if (measured >= 90) want = target;            // free-running at the panel's rate: the console's own rate instead
    // The panel itself is holding the frames (set_swap_interval): the measured rate is then the panel's real one,
    // which drifts a little from its named one (a "120 Hz" panel here measures 118.52). The ask must name the rate
    // the game was made for, not that measurement, or the system is asked for an odd 59.
    if (g_swap_interval >= 1) want = target;
    if (want < 10 || want > 240 || want == asked) return;
    static int (*set_rate)(void *, float, int8_t);
    static int looked, no_symbol, red_once;
    if (!looked) {
        looked = 1;
        void *h = dlopen("libnativewindow.so", RTLD_NOW);
        if (h) set_rate = (int (*)(void *, float, int8_t))dlsym(h, "ANativeWindow_setFrameRate");
        if (!set_rate) no_symbol = 1;
    }
    if (no_symbol) {
        if (!red_once++) GRED("this Android has no ANativeWindow_setFrameRate: the game's frames follow the panel's own rate");
        return;
    }
    int r = set_rate(g_win, (float)want, 1 /*FRAME_RATE_COMPATIBILITY_FIXED_SOURCE*/);
    GLOG("the window is asked for %d frames a second (the game presents at %d per second)%s", want, measured,
         r ? " — the system did not take it" : "");
    asked = want;
}

// The game's own window surface: its native window handle names nothing this process has (the window is the
// launcher's), so the window comes from take_window_at and the game's configuration is kept for a replacement.
HOOK(eglCreateWindowSurface, EGLSurface, EGLDisplay d, EGLConfig cfg, void *native, const EGLint *attr) {
    (void)native;
    if (d != g_dpy || !cfg) return EGL_NO_SURFACE;
    g_win_cfg = cfg;
    if (!take_window_at(0, 0, attr)) return EGL_NO_SURFACE;
    g_surf_game = g_win_surf;
    return g_win_surf;
}

// A window surface stopped working (its swap failed, the window went away): the replacement is a different object
// and the game never learns its name. Its queries about the old one are answered from the new one's real size —
// the game sizes its views by this answer, and what the game draws, what it is told, and what reaches the screen
// must be one size. Everything else about the surface the driver answers itself.
HOOK(eglQuerySurface, EGLBoolean, EGLDisplay d, EGLSurface s, EGLint a, EGLint *v) {
    REAL(eglQuerySurface); if (!r_) return EGL_FALSE;
    if (s == g_surf_game && g_win_surf && g_win_surf != s) {
        if (a == EGL_WIDTH && v) { *v = win_w; return EGL_TRUE; }
        if (a == EGL_HEIGHT && v) { *v = win_h; return EGL_TRUE; }
    }
    FP_IN; EGLBoolean ok = r_(d, s, a, v); FP_OUT;
    return ok;
}

// The frame's deadline: this is what holds a step-per-swap engine at its own rate.
HOOK(eglSwapBuffers, EGLBoolean, EGLDisplay d, EGLSurface s) {
    REAL(eglSwapBuffers); if (!r_) return EGL_FALSE;
    if (s != g_surf_game) { FP_IN; EGLBoolean ok = r_(d, s); FP_OUT; return ok; }   // another EGL user's surface (the NVN interop's)
    static int shown, shot, shot_ask = -1;
    shown++;
    if (shot_ask < 0) {   // PEANUTS: DM_GL_SHOT = how many of the game's frames to write out as images
        shot_ask = getenv("DM_GL_SHOT") ? atoi(getenv("DM_GL_SHOT")) : 0;
        g_motion = getenv("DM_GL_MOTION") ? 1 : 0;   // and DM_GL_MOTION = whether the picture is new on every swap
        if (g_motion) GLOG("watching whether each swap carries a new picture (DM_GL_MOTION): the frame-time window is quiet while this runs");
    }
    // The first <n> in a row, and while the switch is set one every 600 frames after that: frames 1 and 3 of a
    // run are 16 ms apart, and both being identical says nothing about whether the game animates — a minute
    // apart, it says whether the game is drawing new pictures or sitting at a screen (2026-11-28, Demon
    // Throttle: the picture on the screen was byte-identical to the game's own frame 2, which this asks about).
    if (!g_win_surf) take_window_at(g_vp[2], g_vp[3], NULL);   // first frame, or the window went away (rotation, the launcher resumed): take the new one
    if (g_win_surf) {
        int read_this_frame = 0;   // a frame this file stopped to read the picture back: see pace_measure below
        if (shot < shot_ask || (shot_ask && shown % 600 == 0 && shot < shot_ask + 20)) {
            read_back_frame(++shot);   // what the game put in this buffer, beside what the panel shows
            read_this_frame = 1;
        }
        // From the window being taken, the surface the game's context is current on *is* the window: its next
        // frame is drawn in the window's own back buffer, at the size its queue really has, and the swap shows
        // it. No copy in between. After a replacement the context sits on the old surface: put it back on the one
        // that reaches the screen.
        if (g_win_surf != g_surf_game) {
            __typeof__(&eglGetCurrentContext) get_c = (__typeof__(&eglGetCurrentContext))sym("eglGetCurrentContext");
            __typeof__(&eglGetCurrentSurface) get_s = (__typeof__(&eglGetCurrentSurface))sym("eglGetCurrentSurface");
            __typeof__(&eglMakeCurrent) make = (__typeof__(&eglMakeCurrent))sym("eglMakeCurrent");
            EGLContext c = get_c ? get_c() : EGL_NO_CONTEXT;
            EGLSurface cur = get_s ? get_s(EGL_DRAW) : EGL_NO_SURFACE;
            if (c != EGL_NO_CONTEXT && cur != g_win_surf) {
                static int said;
                if (!make || !make(d, g_win_surf, g_win_surf, c)) {
                    if (!said++) GRED("the game's context would not become current on the window surface: its frames cannot be shown (eglGetError %s)", gl_egl_err());
                    drop_window();
                    return EGL_TRUE;
                }
                GLOG("the game's context is current on the window surface: its frames go to the window directly, %dx%d", win_w, win_h);
            }
        }
        static int ts_asked;
        if (!ts_asked) { ts_asked = 1; ask_panel_timings(); }   // the surface the frames go to asks for the panel's composition timing: its grid is what the frames are aimed at
        if (g_motion) motion_probe();   // whether this swap carries a new picture at all (its cost, like the shot's, is kept out of the frame-time window below)
        pace_swap();   // the frame goes at its deadline: this is what holds a step-per-swap engine at its own rate
        long long woke = g_pace_late; g_pace_late = 0;   // the pacer's own lateness belongs to the frame about to be swapped
        unsigned long long fid = g_ts_on ? show_id_take() : 0;   // the number this frame will be known by at the panel
        long long t0 = mono_ns();
        EGLBoolean ok = r_(d, g_win_surf);
        long long t1 = mono_ns();
        if (fid) show_seen(fid);   // and what the panel did with the frame queued a few swaps before this one
        static long long last_t;   // the moment of the previous swap: the game's own step cadence
        // Two things that are not the game's pacing are left out of the window: a gap of more than a quarter of a
        // second (a load, a pause, the launcher coming back), and a frame this file stopped to read the picture
        // back — DM_GL_SHOT costs about 155 ms of readback and file write per frame it saves, which is what the
        // "max 167 ms" of the first runs was (2026-11-28), and DM_GL_MOTION reads bands of every frame. The frame
        // is still swapped; only its sample is dropped, so the two picture probes say nothing through the clock.
        if (last_t && !read_this_frame && !g_motion && t0 - last_t < 250000000LL) pace_measure(t0 - last_t, t1 - t0, woke);
        last_t = t0;
        if (pace_n >= PACE_WINDOW) pace_report(fps_target());
        if (shown == 1) GLOG("the first frame goes to the screen through the driver's EGL%s", ok ? "" : " — it failed");
        if (ok) {
            // A frame the panel shows is a frame the host has to account for: the frame-time ring the overlay's
            // graph and the second screen's stats page read, the companion's tick, and the launcher's frame-rate
            // numbers. Without these a GL title showed no graph at all (measured on the AYN Thor, 2026-11-28:
            // "the frametime graph is not working on the second screen"). Same order as the Vulkan present, and
            // one thread: the swap here is the game's own present.
            vka_ctl_gl_present();
            dm_guest_frame_tick();
            if (peanuts_tick) peanuts_tick();
            nxhost_present_note(1);
        }
        // Whether the driver's swap waits for the panel is what settles a game that "runs too fast": a swap that
        // returns at once is a game drawing as fast as it can, and the game's own swap-interval ask (below) is the
        // only thing that asks for the other.
        static struct timespec last;
        static long since;
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (!since) last = now;
        if (++since >= 60) {
            long ms = (now.tv_sec - last.tv_sec) * 1000 + (now.tv_nsec - last.tv_nsec) / 1000000;
            GLOG("%d frames in %ld ms: the game presents at %d.%d per second", since, ms,
                 ms ? (int)(since * 1000 / ms) : 0, ms ? (int)(since * 10000 / ms) % 10 : 0);
            if (ms >= 200) {
                int rate = (int)(since * 1000 / ms);
                vote_frame_rate(rate);       // ask the system for the panel rate the content has
            }                               // a block too short to measure is not an answer
            last = now; since = 0;
        }
        if (!ok) {   // the window is gone (rotation, the launcher resumed): the next frame asks for the new one
            GRED("eglSwapBuffers on the window surface: eglGetError %s", gl_egl_err());
            drop_window();
        }
        return ok;
    }
    if (shot < 3) {   // no window in this process: what the game drew is still the measurement worth having
        shot++;
        read_back_frame(shot);
    }
    return EGL_TRUE;
}

// The game's own vsync ask goes to the driver, which is the only thing that can pace the swap. Answering TRUE
// here without forwarding it (as the standalone front first did) leaves the window's queue at its own default, and
// the game draws as fast as it can: Demon Throttle ran too fast for its own animation on the device (2026-11-28).
HOOK(eglSwapInterval, EGLBoolean, EGLDisplay d, EGLint interval) {
    __typeof__(&eglSwapInterval) drv_swap_interval = (__typeof__(&eglSwapInterval))sym("eglSwapInterval");   // core EGL: eglGetProcAddress answers no core name
    FP_IN; EGLBoolean ok = drv_swap_interval ? drv_swap_interval(d, interval) : EGL_FALSE; FP_OUT;
    GLOG("the game asks for a swap interval of %d: the driver %s it%s", interval, ok ? "took" : "refused",
         drv_swap_interval ? "" : " — this Android's EGL is not reachable by name");
    // A number the game gives is written for the display it was made for (interval 1 means "one frame per refresh of
    // a 60 Hz screen"); on a panel that refreshes faster it means that faster rate. Where this file has chosen an
    // interval from the panel's own grid, that one goes back in after the game's ask.
    if (g_swap_interval >= 0 && g_swap_interval != interval) {
        int want = g_swap_interval;
        g_swap_interval = -1;   // force the ask again: the game's number is now what the driver holds
        GRED("the game's swap interval of %d is its own display's; the host's of %d refreshes of this panel goes back in", interval, want);
        set_swap_interval(want, fps_target());
    }
    return ok;
}

// The rest of a GL title's EGL imports: its handles are the driver's own (the display, the configurations, the
// context and the surfaces above all answer with real ones), so these go through as they are.
FWD(EGLint, eglQueryAPI, (void), ())
FWD(EGLBoolean, eglGetConfigAttrib, (EGLDisplay d, EGLConfig c, EGLint a, EGLint *v), (d, c, a, v))
FWD(EGLBoolean, eglGetConfigs, (EGLDisplay d, EGLConfig *c, EGLint n, EGLint *num), (d, c, n, num))
// The window surface this file made is never destroyed by the game's call. A GameMaker runner destroys and
// re-creates its EGL surface when the library applet closes (measured 2026-11-28 on the AYN Thor): forwarding
// the destroy left the queue connected to nothing for a moment, our next swap failed EGL_BAD_SURFACE, the
// re-take put a fresh surface on the queue, and the game's own re-create then failed the queue's api_connect
// with EGL_BAD_ALLOC and the game segfaulted. One window, one buffer queue, one surface: the game's destroy
// and re-create are answered with the surface it already has.
HOOK(eglDestroySurface, EGLBoolean, EGLDisplay d, EGLSurface s) {
    if (s && (s == g_win_surf || s == g_surf_game)) {
        GLOG("the game destroyed the window's surface: kept — its frames keep going to the same buffer queue");
        return EGL_TRUE;
    }
    __typeof__(&eglDestroySurface) fn = (__typeof__(&eglDestroySurface))sym("eglDestroySurface");
    return fn ? fn(d, s) : EGL_FALSE;
}
FWD(EGLDisplay, eglGetCurrentDisplay, (void), ())
FWD(EGLContext, eglGetCurrentContext, (void), ())
FWD(EGLSurface, eglGetCurrentSurface, (EGLint which), (which))
