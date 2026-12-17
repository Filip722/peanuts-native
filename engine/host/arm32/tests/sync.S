// Synthetic A32 stubs at main+0x500. Encode the wait index above Result
// so the one-word host test ABI can verify both output registers.
.syntax unified
.arm
.text
    svc #0x18
    orr r0,r0,r1,lsl #16
    bx lr
.org 0x10
    svc #0x19
    bx lr
.org 0x20
    svc #0x16
    bx lr
.org 0x30
    svc #0x0b
    mov r0,#0
    bx lr
.org 0x40
    push {r1,r2}
    mov r1,sp
    mov r2,#2
    svc #0x18
    add sp,sp,#8
    orr r0,r0,r1,lsl #16
    bx lr

// A waits without handles for 2^32 ns or cancellation, then polls.
// Its output block begins with the handle written by CreateThread.
.org 0x60
    mov r4,r0
    mov r0,#0
    mov r1,#0
    mov r2,#0
    mov r3,#1
    svc #0x18
    str r0,[r4,#4]
    mov r0,#0
    mov r3,#0
    svc #0x18
    str r0,[r4,#8]
    svc #10

// B waits on the handle in A's preceding block.
.org 0x90
    mov r4,r0
    sub r1,r4,#64
    mov r0,#0
    mov r2,#1
    mov r3,#1
    svc #0x18
    str r0,[r4,#4]
    str r1,[r4,#8]
    mov r3,#1
    str r3,[r4,#12]
    svc #10

// Long sleep and indefinite wait for cooperative shutdown checks.
.org 0xc0
    mov r0,#0
    mov r1,#1
    svc #0x0b
    svc #10
.org 0xd0
    mvn r0,#0
    mov r1,#0
    mov r2,#0
    mvn r3,#0
    svc #0x18
    svc #10
