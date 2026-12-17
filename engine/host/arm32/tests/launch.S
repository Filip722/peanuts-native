// First module entry branches here. The guest creates and waits for its own
// worker without returning to a test harness between SVCs.
.syntax unified
.arm
.text
// Each thread must have its own writable current-thread object after the TLR.
.macro check_current
    mrc p15,0,r2,c13,c0,3
    ldr r3,[r2,#0x1fc]
    add r2,r2,#0x200
    cmp r3,r2
    bne failed
    str r2,[r3,#0xf0]
.endm

    check_current
    cmp r0,#0
    bne failed
    movw r5,#0x1001
    cmp r1,r5
    bne failed
    svc #0x25
    cmp r0,#0
    bne failed
    cmp r1,#0x51
    bne failed
    mov r0,#33
    adr r1,child
    movw r6,#0x8080
    movt r6,#0x0041             // main data + 128
    mov r2,r6
    mov r3,#0x10400000
    mov r4,#0
    svc #8
    cmp r0,#0
    bne failed
    str r1,[r6]
    mov r0,r1
    svc #9
    cmp r0,#0
    bne failed
    mov r0,#0
    mov r1,r6
    mov r2,#1
    mov r3,#1                   // 2^32 ns timeout
    svc #0x18
    cmp r0,#0
    bne failed
    cmp r1,#0
    bne failed
    ldr r0,[r6]
    svc #0x16
    cmp r0,#0
    bne failed
    ldr r0,[r6,#4]
    cmp r0,#42
    bne failed
    str r0,[r6,#8]
    svc #10
failed:
    udf #0

child:
    check_current
    mov r4,r0
    mov r0,#41
    movw r1,#0x20
    movt r1,#0x0043             // sdk + 65536 + 32
    blx r1
    str r0,[r4,#4]
    svc #10
    udf #0
