@ Overlay 2 (0x02090000): alone at its address; calls into the shared slot and tail-branches to main.
    .include "common.inc"
    .text
    .arm
    .p2align 2

FUNC ov2_double_plus
    add r0, r0, r0
    add r0, r0, #0x21
    bx lr
ENDF ov2_double_plus

FUNC ov2_call_ov01
    push {r4, lr}
R_ov01_1:
    bl ov0_entry
    add r0, r0, #1
    pop {r4, pc}
ENDF ov2_call_ov01

FUNC ov2_tail_main
    add r0, r0, #4
R_main_1:
    b main_helper_add
ENDF ov2_tail_main
