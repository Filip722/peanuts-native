// Fixture at main+0x400. Pack the signed CPU into the upper 16 bits
// of the first test argument so the four-argument host can exercise r4.
.syntax unified
.arm
.text
    push {r4,lr}
    asr r4,r0,#16
    uxth r0,r0
    svc #8
    str r1,[r2]
    pop {r4,pc}
.org 0x20
    svc #9
    bx lr
.org 0x30
    svc #9
    udf #0                     // parent trap after launching a worker
.org 0x40
    push {r4,lr}
    mov r4,r1
    svc #9
    cmp r0,#0
    popne {r4,pc}
    mov r0,r4
    svc #9
    pop {r4,pc}
.org 0x60
    svc #10
    udf #0
.org 0x70
    bx lr                      // illegal worker return

.org 0x78
    svc #0x1e                   // standalone rendezvous clock
    svc #10

// Worker receives the address of its own result block in r0.
.org 0x80
    mov r5,r0
    str sp,[r5,#4]
    mrc p15,0,r6,c13,c0,3
    str r6,[r5,#8]
    sub sp,sp,#256
    ldr r7,[sp]
    str r7,[r5,#12]
    ldr r7,[r6,#16]
    str r7,[r5,#16]
    str r5,[sp]
    mvn r7,r5
    str r7,[r6,#16]
    movw r8,#0x8000
    movt r8,#0xffff
    mov r1,r8
    svc #0x25
    str r0,[r5,#20]
    str r1,[r5,#24]
    str r2,[r5,#28]
    mov r1,r8
    svc #0x0c
    str r1,[r5,#32]
    svc #0x10
    str r0,[r5,#36]
    ldr r7,[sp]
    str r7,[r5,#40]
    ldr r7,[r6,#16]
    str r7,[r5,#44]
    add sp,sp,#256
    svc #10
    udf #0                     // ExitThread must never return
