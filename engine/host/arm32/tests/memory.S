// Synthetic A32 memory service entries at main+0x600.
.syntax unified
.arm
.text
    svc #1
    cmp r0,#0
    moveq r0,r1                // expose the heap base on success
    bx lr
.org 0x10
    svc #2
    bx lr
.org 0x20
    svc #4
    bx lr
.org 0x30
    svc #5
    bx lr
.org 0x40
    svc #6
    orr r0,r0,r1               // PageInfo must be zero
    bx lr
.org 0x50
    str r1,[r0]
    ldr r0,[r0]
    bx lr
.org 0x60
    ldr r0,[r0]
    bx lr
.org 0x70
    svc #0x104                 // same low byte as MapMemory
    bx lr
