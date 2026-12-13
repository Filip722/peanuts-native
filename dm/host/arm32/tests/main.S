.syntax unified
.arm
.text
.global test_entry
.type test_entry,%function
test_entry:
    push {r4,lr}
    ldr r4, [r1]
    add r0,r0,r4
    bl worker
    add r0,r0,#1
    pop {r4,pc}
.data
.global pointers
pointers:
    .word local_data
    .word factor+4
local_data:
    .word 7
