@ ITCM (0x01FF8000): calls back into main.
    .include "common.inc"
    .text
    .arm
    .p2align 2

FUNC itcm_mix
    push {r4, lr}
    eor r0, r0, r1, ror #3
R_main_1:
    bl main_helper_add
    add r0, r0, #9
    pop {r4, pc}
ENDF itcm_mix
