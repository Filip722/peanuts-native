.syntax unified
.arm
.text
.global service
.type service,%function
service:
    push {r4,lr}
    svc #0x42
    bl host_adjust
    pop {r4,pc}
.data
.global factor
.type factor,%object
factor:
    .word 5
    .word 13
.size factor,8
