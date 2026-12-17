// Standalone VI test. The guest owns this synthetic event layout.
.syntax unified
.arm
.text
    push {r4,lr}
    blx r2
    pop {r4,pc}
.org 0x20
    cmp r1,#1
    cmpeq r2,#1
    movne r0,#1
    bxne lr
    mov r3,r0
    svc #0x45
    str r1,[r3]
    str r2,[r3,#4]
    bx lr
.org 0x50
    ldr r0,[r0]
    bx lr
