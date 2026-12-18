// Synthetic mutex and condition calls at main+0x900.
.syntax unified
.arm
.text
    svc #0x1a
    bx lr
.org 0x10
    svc #0x1b
    bx lr
.org 0x20
    mov r4,#0
    svc #0x1c
    bx lr
.org 0x30
    svc #0x1d
    bx lr

// Worker block: handle, mutex address, key address, result, owner on wake.
// Leave the mutex locked for deterministic handoff from the test driver.
.org 0x40
    mov r5,r0
    ldr r0,[r5,#4]
    ldr r1,[r5,#8]
    ldr r2,[r5]
    mov r3,#0
    mov r4,#1                   // 2^32 ns, catches lost high words
    svc #0x1c
    b record
.org 0x60
    mov r5,r0
    movw r0,#0x1001
    ldr r1,[r5,#4]
    ldr r2,[r5]
    svc #0x1a
record:
    str r0,[r5,#12]
    ldr r1,[r5,#4]
    ldr r1,[r1]
    str r1,[r5,#16]
    svc #10
    udf #0

.org 0xa0
    mov r5,r0
    ldr r0,[r5,#4]
    ldr r1,[r5,#8]
    ldr r2,[r5]
    mvn r3,#0
    mvn r4,#0
    svc #0x1c
    b record
