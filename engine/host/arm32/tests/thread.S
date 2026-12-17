// A32 synthetic query stubs. Pass a result buffer in r0 and distinct
// arguments in r1-r3. Save outputs before returning through the sentinel.
.syntax unified
.arm
.text
.macro query offset, number
    .org \offset
    push {r4,lr}
    mov r4,r0
    svc #\number
    str r0,[r4]
    str r1,[r4,#4]
    str r2,[r4,#8]
    str r3,[r4,#12]
    pop {r4,pc}
.endm
query 0x00, 0x25
query 0x20, 0x0c
query 0x40, 0x0e
query 0x60, 0x10
query 0x80, 0x125  // same low byte as GetThreadId
query 0xa0, 0x108  // same low byte as CreateThread

// Read the old TLS and stack cookies, then write the next pair. Each
// instance enters with the same guest addresses but a private mapping.
.org 0xc0
    sub sp,sp,#256
    mrc p15,0,r2,c13,c0,3
    ldr r3,[r2,#16]
    str r3,[r0]
    ldr r3,[sp]
    str r3,[r0,#4]
    str r1,[r2,#16]
    mvn r1,r1
    str r1,[sp]
    add sp,sp,#256
    bx lr
