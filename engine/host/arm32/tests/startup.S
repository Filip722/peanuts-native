// Synthetic SDK entry points, 8 bytes apart. A shared TLS counter checks
// the exact call order across modules. Mirror progress in main's BSS.
.syntax unified
.arm
.text
.macro step number
    mov r5,#\number
    b check
.endm
    step 0
    step 1
    step 2
    step 3
    step 4
    step 5
    step 6
    step 7
    step 8
    step 9
    step 10
check:
    cmp r1,#0
    bne failed
    cmp r5,#1
    movweq r2,#0x1001
    beq compare
    cmp r5,#4
    moveq r2,#1
    beq compare
    cmp r5,#5
    bne advance
    ldr r2,[r0,#4]
    cmp r2,#0
    bne failed
    ldr r2,[r0]
    ldr r0,[r2]
    movw r2,#0x6167
    movt r2,#0x656d
compare:
    cmp r0,r2
    bne failed
advance:
    mrc p15,0,r2,c13,c0,3
    ldr r3,[r2,#16]
    cmp r5,r3
    bne failed
    add r3,r3,#1
    str r3,[r2,#16]
    movw r2,#0x8080
    movt r2,#0x0040
    str r3,[r2]
    mov r1,#123
    bx lr
failed:
    udf #0
