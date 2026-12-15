.syntax unified
.arm
.text
    svc #0x29
    movw r12, #0x81c0
    movt r12, #0x0041
    str r0, [r12]
    str r1, [r12, #4]
    str r2, [r12, #8]
    str r3, [r12, #12]
    bx lr
.org 0x30
    svc #0x129
    bx lr
