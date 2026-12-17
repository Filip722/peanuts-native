.syntax unified
.arm
.text
.global worker
.type worker,%function
worker:
    push {r4,lr}
    ldr r4, .Loffset
.Lread:
    ldr r4, [pc,r4]
    ldr r4, [r4]
    mul r0,r4,r0
    bl service
    add r0,r0,#3
    pop {r4,pc}
.Loffset:
    .word factor(GOT_PREL)-((.Lread+8)-.)
