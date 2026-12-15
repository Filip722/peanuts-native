/* What the a32 runtime asks of the host it runs in: the app's host (a32_host_app.c) or a device test. */
#pragma once
#include "a32_ctx.h"

/* a guest svc #num: serve it from c's registers and return 1, or return 0 to stop the run (A32_STOP_SVC_UNHANDLED) */
int a32_host_svc(a32_ctx *c, uint32_t num);
/* an instruction the translator left to the host (word at c->next_pc): serve it, set c->next_pc to where the guest
   resumes and return 1, or return 0 to stop the run (A32_STOP_UNDEF) */
int a32_host_undef(a32_ctx *c, uint32_t word);
void a32_host_log(const char *fmt, ...);
/* a guest call of bridge slot slot (a32_rt.h): make it as the host function's call, set c->next_pc to where the guest resumes and return 1, or
   return 0 to stop the run (A32_STOP_BRIDGE) */
int a32_host_bridge(a32_ctx *c, uint32_t slot);
/* guest code reached pc, which no module translates: serve it (as a call of a host function a stand-in names) setting c->next_pc and return
   1, or return 0 to stop the run (A32_STOP_MISS) */
int a32_host_miss(a32_ctx *c, uint32_t pc);
/* the host's 64-bit svc handler (svc_dispatch's convention: x0..x7 in regs[], results back in regs[]): 1 if served */
int a32_host_svc64(uint32_t num, uint64_t *regs);
