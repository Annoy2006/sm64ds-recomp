@ Overlay 1 (0x02080000), the other occupant of overlay 0's slot.
    .include "common.inc"
    .text
    .arm
    .p2align 2

FUNC ov1_entry
    .rept 12
    add r0, r0, #3
    .endr
    push {r4, lr}
    eor r0, r0, #0xFF0
    bl main_helper_add          @ no relocation: resolved through the resident modules
    pop {r4, pc}
ENDF ov1_entry

    .org 0x80
    .thumb
    .thumb_func
FUNC ov1_thumb_entry
    movs r1, #0x33
    muls r0, r1
    subs r0, #9
    bx lr
ENDF ov1_thumb_entry
