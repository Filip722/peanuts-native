// Calls and returns (local .L labels, so bl resolves without relocations): each entry is one case of check_calls (calls_checks.h). The return ring must give the same results as the full lookup.
.syntax unified
.arm
.text
    b .Lnested        // +0x00: ((r0 + 3) * 2) + 1
    b .Lrecurse       // +0x04: r0 + (r0 - 1) + ... + 1, deeper than the ring
    b .Lunwind        // +0x08: a jump past two frames, then a normal call: 5 + 100 + 7
    b .Lindirect      // +0x0c: blx through a register, returns by pop {pc}, ldr pc and mov pc
    b .Lflags         // +0x10: a callee's cmp decides the caller's conditional move
    b .Lcond_call     // +0x14: blne taken and not taken

.Lnested:
    push {r4, lr}
    bl .Ln_mid
    add r0, r0, #1
    pop {r4, pc}
.Ln_mid:
    push {r4, lr}
    bl .Ln_leaf
    lsl r0, r0, #1
    pop {r4, pc}
.Ln_leaf:
    add r0, r0, #3
    bx lr

.Lrecurse:
    push {r4, lr}
    movs r4, r0
    beq 1f
    sub r0, r0, #1
    bl .Lrecurse
    add r0, r0, r4
1:  pop {r4, pc}

.Lunwind:
    push {r4, r5, r6, lr}
    mov r5, sp
    adr r6, 2f
    bl .Lu_mid
    mov r0, #99         // skipped: u_leaf jumps to 2f
2:  add r0, r0, #100
    mov r4, r0
    mov r0, #4
    bl .Ln_leaf           // a call after the unwind still returns correctly
    add r0, r0, r4
    pop {r4, r5, r6, pc}
.Lu_mid:
    push {r4, lr}
    bl .Lu_leaf
    add r0, r0, #1000   // skipped
    pop {r4, pc}
.Lu_leaf:
    mov r0, #5
    mov sp, r5          // drop u_mid's frame, as longjmp does
    bx r6

.Lindirect:
    push {r4, r5, r6, lr}
    mov r4, r0
    adr r3, .Li_pop
    blx r3              // r0 = r4 + 10
    mov r5, r0
    mov r0, r4
    adr r3, .Li_ldr
    blx r3              // r0 = r4 + 20
    add r5, r5, r0
    mov r0, r4
    adr r3, .Li_mov
    blx r3              // r0 = r4 + 30
    add r0, r0, r5
    pop {r4, r5, r6, pc}
.Li_pop:
    push {r4, lr}
    add r0, r0, #10
    pop {r4, pc}
.Li_ldr:
    str lr, [sp, #-4]!
    add r0, r0, #20
    ldr pc, [sp], #4
.Li_mov:
    add r0, r0, #30
    mov pc, lr

.Lflags:
    push {r4, lr}
    bl .Lf_cmp            // returns with the flags of r0 - r1
    movgt r0, #1
    movle r0, #0
    pop {r4, pc}
.Lf_cmp:
    push {r4, lr}
    cmp r0, r1
    pop {r4, pc}

.Lcond_call:
    push {r4, lr}
    mov r4, r0
    cmp r1, #0
    blne .Ln_leaf         // r0 + 3 when r1 != 0
    add r0, r0, #1
    pop {r4, pc}
