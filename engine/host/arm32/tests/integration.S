// Synthetic worker at main+0x700. Each worker owns one 64-byte result record.
.syntax unified
.arm
.text
    mov r4,r0
    mrc p15,0,r5,c13,c0,3
    ldr r6,[r4,#48]
    str r6,[r5,#16]
    sub sp,sp,#256
    str r6,[sp]

    // Wait without targets until cancellation, with a 2^32 ns failsafe.
    mov r0,#0
    mov r1,#0
    mov r2,#0
    mov r3,#1
    svc #0x18
    str r0,[r4,#4]
    ldr r7,[sp]
    str r7,[r4,#8]
    ldr r7,[r5,#16]
    str r7,[r4,#12]
    str r5,[r4,#16]
    movw r1,#0x8000
    movt r1,#0xffff
    svc #0x25
    str r1,[r4,#20]
    add sp,sp,#256
    svc #10
    udf #0
