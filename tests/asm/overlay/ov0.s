@ Overlay 0 (0x02080000). Shares its address range with overlay 1; the first 52 bytes of ov0_entry
@ and ov1_entry are identical, so the dispatcher's check has to look further.
    .include "common.inc"
    .text
    .arm
    .p2align 2

FUNC ov0_entry
    .rept 12
    add r0, r0, #3
    .endr
    push {r4, lr}
R_main_1:
    bl main_helper_add
    bl ov0_local                @ same overlay, no relocation
    pop {r4, pc}
ENDF ov0_entry

FUNC ov0_local
    mov r1, r0, lsr #2
    add r0, r0, r1
    bx lr
ENDF ov0_local

    .org 0x80
    .thumb
    .thumb_func
FUNC ov0_thumb_entry
    adds r0, r0, #7
    lsls r1, r0, #2
    eors r0, r1
    bx lr
ENDF ov0_thumb_entry
