// ARMv7 guest. Save three 64-bit results and one check word in 28 bytes.
// Use nonadjacent register pairs and preserve the SVC return across CNTVCT.
.syntax unified
.arm
.text
.global sample_counters
.type sample_counters,%function
sample_counters:
    push {r4-r10,lr}
    mov r8,r0
    mov r9,r1
    cmp r0,r0
    mrrcne p15,0,r4,r7,c14       // false predicate must not sample
    mrrceq p15,0,r4,r7,c14       // CNTPCT
    movne r3,#0
    movcc r3,#0
    movmi r3,#0
    movvs r3,#0
    cmp r0,r8
    movne r3,#0
    cmp r1,r9
    movne r3,#0
    svc #0x1e                     // GetSystemTick
    cmp r0,r0
    mrrc p15,1,r10,r5,c14        // CNTVCT
    movne r3,#0
    movcc r3,#0
    movmi r3,#0
    movvs r3,#0
    str r4,[r2]
    str r7,[r2,#4]
    str r0,[r2,#8]
    str r1,[r2,#12]
    str r10,[r2,#16]
    str r5,[r2,#20]
    str r3,[r2,#24]
    pop {r4-r10,pc}
.size sample_counters,.-sample_counters
