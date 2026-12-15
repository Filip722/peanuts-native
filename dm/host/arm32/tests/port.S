// Synthetic guest probes. Capture the returned handle and preserved inputs.
.syntax unified
.arm
.text
    svc #0x1f
    str r1,[r2]
    str r3,[r2,#4]
    bx lr
.org 0x10
    svc #0x21
    bx lr
.org 0x20
    mrc p15,0,r0,c13,c0,3
    bx lr
.org 0x30
    svc #0x11f
    bx lr
.org 0x40
    svc #0x121
    bx lr
