/* A 32-bit game's main thread and the SDK startup the 64-bit host runs (dm/host/main.c guest_main), through the a32
   runtime: shared by the app's host (a32_host_app.c) and the device boot test (test/a32_boot.c). */
#pragma once
#include "a32_os.h"

/* the main thread: a stack of stack_size at the start of the stack region (recorded as a stack), a ThreadLocalRegion,
   and argv ("game" + args) in guest memory; 0 on success */
int a32_main_thread(a32_os *os, a32_ctx *c, uint32_t stack_size, int argc, const char *const *argv);
/* runs _init_libc0, nnosInitialize(hmain, 0), _init_libc1, nninitInitializeSdkModule, SetHostArgc/Argv, nninitStartup,
   _init_libc2, each module's DT_INIT and nnMain, stopping at the first that does not return: its a32_stop (RETURN when
   nnMain returned); *step names the step */
int a32_start(a32_os *os, a32_ctx *c, uint32_t hmain, const char **step);
