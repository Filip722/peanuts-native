// The setters return only r0. Record the other priority inputs through r2.
.syntax unified
.arm
.text
    svc #0x0d
    str r1,[r2]
    str r3,[r2,#4]
    bx lr
.org 0x10
    svc #0x0f
    bx lr
.org 0x20
    svc #0x10d
    bx lr
.org 0x30
    svc #0x10f
    bx lr
