@ Main module (0x02000000): calls into ITCM and into the overlays.
    .include "common.inc"
    .text
    .arm
    .p2align 2

@ BL into the slot at 0x02080000, where ov0 or ov1 is loaded: dispatched at run time.
FUNC main_call_ov01
    push {r4, lr}
    add r0, r0, #1
R_ov01_1:
    bl ov0_entry
    eor r0, r0, r1
    pop {r4, pc}
ENDF main_call_ov01

@ BL into ov2, the only overlay at its address: a direct call.
FUNC main_call_ov2
    push {r4, lr}
    mov r4, r0
R_ov2_1:
    bl ov2_double_plus
    add r0, r0, r4
    pop {r4, pc}
ENDF main_call_ov2

FUNC main_call_itcm
    push {r4, lr}
R_itcm_1:
    bl itcm_mix
    sub r0, r0, #7
    pop {r4, pc}
ENDF main_call_itcm

@ Function pointer to Thumb code in ov0/ov1 (both have a Thumb function at the same address).
FUNC main_fptr_ov01
    push {r4, lr}
    ldr r12, 1f
    blx r12
    add r0, r0, #0x100
    pop {r4, pc}
RL_ov01_2:
1:  .word ov0_thumb_entry
ENDF main_fptr_ov01

@ BL into the middle of main_mid_host: needs an extra entry point.
FUNC main_mid_caller
    push {r4, lr}
    mov r1, #5
    bl main_mid_host_inner
    add r0, r0, #2
    pop {r4, pc}
ENDF main_mid_caller

FUNC main_mid_host
    add r0, r0, r0
main_mid_host_inner:
    add r0, r0, r1, lsl #2
    bx lr
ENDF main_mid_host

@ Function pointer to a dsd label inside main_label_host.
FUNC main_label_fptr
    push {r4, lr}
    ldr r12, 2f
    blx r12
    eor r0, r0, #0x5A
    pop {r4, pc}
2:  .word E_label_inner
ENDF main_label_fptr

FUNC main_label_host
    mov r0, #0
E_label_inner:
    add r0, r0, r2
    mul r3, r0, r1
    mov r0, r3
    bx lr
ENDF main_label_host

@ Called from ITCM and the overlays.
FUNC main_helper_add
    add r0, r0, r1
    add r0, r0, #0x11
    bx lr
ENDF main_helper_add

@ Thumb: BL into the middle of another Thumb function.
    .thumb
    .p2align 1
    .thumb_func
FUNC main_thumb_mid_caller
    push {r4, lr}
    movs r1, #3
    bl main_thumb_host_inner
    adds r0, #1
    pop {r4, pc}
ENDF main_thumb_mid_caller

    .p2align 1
    .thumb_func
FUNC main_thumb_host
    lsls r0, r0, #1
    .type main_thumb_host_inner, %function
    .thumb_func
main_thumb_host_inner:
    adds r0, r0, r1
    bx lr
ENDF main_thumb_host
