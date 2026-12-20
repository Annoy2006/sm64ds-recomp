@ Hand-written control-flow tests for tests/difftest.py (suite "asm").
@ Inputs: r0-r7 random values, r8-r11 pointers into the data area (r11 4-aligned, r10 any byte),
@ r12 a small multiple of 8, sp a valid stack, lr the return sentinel.

    .syntax unified
    .text

    .macro arm_func name
    .arm
    .global \name
    .type \name, %function
    .p2align 2
\name:
    .endm

    .macro thumb_func name
    .thumb
    .global \name
    .type \name, %function
    .p2align 2
    .thumb_func
\name:
    .endm

@ ---- ARM ------------------------------------------------------------------------------------------------

arm_func loop_sum               @ sum of 1..(r0 & 63), backward branch
    and r1, r0, #63
    mov r0, #0
1:  cmp r1, #0
    beq 2f
    add r0, r0, r1
    sub r1, r1, #1
    b 1b
2:  bx lr
    .size loop_sum, .-loop_sum

arm_func call_chain             @ direct call, push/pop return
    push {r4, lr}
    mov r4, r0
    bl loop_sum
    add r0, r0, r4
    pop {r4, pc}
    .size call_chain, .-call_chain

arm_func fib                    @ recursion: fib(r0 & 15)
    push {r4, r5, lr}
    and r4, r0, #15
    cmp r4, #2
    movlo r0, r4
    blo 1f
    sub r0, r4, #1
    bl fib
    mov r5, r0
    sub r0, r4, #2
    bl fib
    add r0, r0, r5
1:  pop {r4, r5, pc}
    .size fib, .-fib

arm_func switch_add             @ CodeWarrior switch: addls pc, pc, rX, lsl #2
    and r0, r0, #7
    cmp r0, #5
    addls pc, pc, r0, lsl #2
    b 9f
    b 10f
    b 11f
    b 12f
    b 13f
    b 14f
    b 15f
9:  mov r0, #100
    bx lr
10: mov r0, #10
    bx lr
11: mov r0, #11
    bx lr
12: mov r0, #12
    bx lr
13: mov r0, #13
    bx lr
14: mov r0, #14
    bx lr
15: mov r0, #15
    bx lr
    .size switch_add, .-switch_add

arm_func switch_ldr             @ CodeWarrior switch: ldrls pc, [pc, rX, lsl #2] with a word table
    and r0, r0, #7
    cmp r0, #4
    ldrls pc, [pc, r0, lsl #2]
    b 8f
    .word 1f, 2f, 3f, 4f, 3f
1:  add r0, r1, #1
    bx lr
2:  sub r0, r1, #2
    bx lr
3:  eor r0, r1, r2
    bx lr
4:  mov r0, r1, ror #4
    bx lr
8:  mvn r0, #0
    bx lr
    .size switch_ldr, .-switch_ldr

arm_func tail_call              @ branch to another function's start
    add r0, r0, #1
    b loop_sum
    .size tail_call, .-tail_call

arm_func cond_return            @ conditional return
    cmp r0, #0x80000000
    bxhs lr
    mvn r0, r0
    bx lr
    .size cond_return, .-cond_return

arm_func ldr_pc_return          @ str lr, [sp, #-4]! / ldr pc, [sp], #4
    str lr, [sp, #-4]!
    bl loop_sum
    eor r0, r0, #0x55
    ldr pc, [sp], #4
    .size ldr_pc_return, .-ldr_pc_return

arm_func interwork_arm          @ BLX immediate into Thumb, BLX register into Thumb
    push {r4, lr}
    blx thumb_double
    mov r4, r0
    ldr r3, =thumb_loop
    blx r3
    add r0, r0, r4
    pop {r4, pc}
    .ltorg
    .size interwork_arm, .-interwork_arm

arm_func mov_lr_pc_call         @ old-style indirect call: mov lr, pc; bx rX
    push {r4, lr}
    mov r4, r1
    ldr r3, =loop_sum
    mov lr, pc
    bx r3
    add r0, r0, r4
    pop {r4, pc}
    .ltorg
    .size mov_lr_pc_call, .-mov_lr_pc_call

arm_func ldr_lr_call            @ call with a constant return address (ldr lr, =X; bx rX), as the SDK's
    push {r4, lr}               @ IRQ handler does; X lies in the same function
    mov r4, r1
    ldr r3, =loop_sum
    ldr lr, =1f
    bx r3
    .ltorg
1:  add r0, r0, r4
    pop {r4, pc}
    .ltorg
    .size ldr_lr_call, .-ldr_lr_call

arm_func ldr_lr_call_other      @ the same with X inside another function (ldr_lr_tail_mid): the callee
    push {r4, lr}               @ returns there, and that code pops this function's frame
    mov r4, r2
    ldr lr, =ldr_lr_tail_mid    @ two instructions before the jump
    ldr r3, =fib
    bx r3
    .ltorg
    .size ldr_lr_call_other, .-ldr_lr_call_other

arm_func ldr_lr_tail            @ on its own: a normal function
    push {r4, lr}
    mov r4, #7
ldr_lr_tail_mid:
    eor r0, r0, r4
    pop {r4, pc}
    .size ldr_lr_tail, .-ldr_lr_tail

arm_func literal_jump           @ ldr r12, =X; ...; bx r12 with X inside another function: the recompiler
    push {r4, lr}               @ finds X before the program runs
    mov r4, r3
    ldr r12, =lit_tail_mid
    ldr r1, =0x1234
    bx r12
    .ltorg
    .size literal_jump, .-literal_jump

arm_func lit_tail               @ on its own: a normal function
    push {r4, lr}
    mov r4, #3
lit_tail_mid:
    add r0, r0, r4
    pop {r4, pc}
    .size lit_tail, .-lit_tail

arm_func literal_mix            @ literal pool in the middle of the code
    ldr r1, =0xDEADBEEF
    ldr r2, =0x12345678
    b 1f
    .ltorg
1:  eor r0, r0, r1
    add r0, r0, r2
    ldr r3, =0x0F0F0F0F
    and r0, r0, r3
    bx lr
    .ltorg
    .size literal_mix, .-literal_mix

arm_func block_copy             @ copy (r0 & 15) + 1 blocks of 4 words with ldmia/stmia in a loop
    push {r4-r7, lr}
    and r0, r0, #15
    add r0, r0, #1
    mov r1, r11
    add r2, r11, #0x400
1:  ldmia r1!, {r3-r6}
    stmia r2!, {r3-r6}
    subs r0, r0, #1
    bne 1b
    ldmdb r2, {r0, r3}
    add r0, r0, r3
    pop {r4-r7, pc}
    .size block_copy, .-block_copy

arm_func stack_frame            @ locals on the stack, strd/ldrd, stmfd/ldmfd with many registers
    stmfd sp!, {r4-r11, lr}
    sub sp, sp, #24
    mov r4, r0
    mov r5, r1
    strd r4, r5, [sp, #8]
    str r2, [sp, #16]
    ldrd r6, r7, [sp, #8]
    ldr r8, [sp, #16]
    add r0, r6, r7
    add r0, r0, r8
    add sp, sp, #24
    ldmfd sp!, {r4-r11, pc}
    .size stack_frame, .-stack_frame

@ ---- Thumb ----------------------------------------------------------------------------------------------

thumb_func thumb_double
    lsls r0, r0, #1
    bx lr
    .size thumb_double, .-thumb_double

thumb_func thumb_loop           @ count bits of r0 with a backward branch
    movs r1, #0
1:  cmp r0, #0
    beq 2f
    lsrs r0, r0, #1
    bcc 1b
    adds r1, #1
    b 1b
2:  movs r0, r1
    bx lr
    .size thumb_loop, .-thumb_loop

thumb_func thumb_calls          @ BL within Thumb, BLX into ARM
    push {r4, lr}
    movs r4, r0
    bl thumb_double
    adds r4, r4, r0
    movs r0, r1
    bl thumb_loop
    adds r4, r4, r0
    movs r0, r2
    blx loop_sum
    adds r0, r0, r4
    pop {r4, pc}
    .size thumb_calls, .-thumb_calls

thumb_func thumb_switch         @ computed jump: add pc, rX (unresolved table)
    movs r1, #3
    ands r0, r1
    lsls r0, r0, #2
    add pc, r0
    nop
    movs r0, #11
    bx lr
    movs r0, #22
    bx lr
    movs r0, #33
    bx lr
    movs r0, #44
    bx lr
    .size thumb_switch, .-thumb_switch

thumb_func thumb_mem            @ register offsets, signed loads, ldmia/stmia
    push {r4-r7, lr}
    mov r2, r11
    movs r3, #12
    str r0, [r2, r3]
    ldrb r4, [r2, r3]
    ldrsh r5, [r2, r3]
    ldrsb r6, [r2, r3]
    strh r4, [r2, #2]
    ldrh r7, [r2, #2]
    stmia r2!, {r0, r4, r5}
    subs r2, #12
    ldmia r2!, {r1, r6, r7}
    adds r0, r1, r6
    adds r0, r0, r7
    pop {r4-r7, pc}
    .size thumb_mem, .-thumb_mem

thumb_func thumb_blx_reg        @ BLX register into ARM, MOV PC, LR return
    push {lr}
    ldr r3, =loop_sum
    blx r3
    pop {r3}
    mov lr, r3
    mov pc, lr
    .ltorg
    .size thumb_blx_reg, .-thumb_blx_reg

thumb_func thumb_literal_jump   @ the same in Thumb: ldr r3, =X; bx r3
    push {r4, lr}
    movs r4, #5
    ldr r3, =(thumb_lit_tail_mid + 1)
    bx r3
    .ltorg
    .size thumb_literal_jump, .-thumb_literal_jump

thumb_func thumb_lit_tail
    push {r4, lr}
    movs r4, #9
thumb_lit_tail_mid:
    eors r0, r4
    pop {r4, pc}
    .size thumb_lit_tail, .-thumb_lit_tail

@ User-bank LDM/STM (^) from IRQ mode, as the SDK's IRQ thread switch uses them: stores and loads r13/r14
@ of the system bank while the IRQ bank is active. r8 points at data memory.
    .arm
    .p2align 2
arm_func user_bank
    push {r4-r7, lr}
    mov r6, sp
    mrs r4, cpsr
    bic r0, r4, #0x1F
    orr r0, r0, #0x92            @ IRQ mode, IRQs off
    msr cpsr_c, r0
    stmia r8, {r13, r14}^        @ system sp and lr
    add r1, r8, #16
    str r6, [r1]                 @ system sp again ...
    add r2, r6, #0           
    sub r3, r6, #0
    mov r5, #0x55
    str r5, [r1, #4]             @ ... and a new system lr: 0x55
    ldmia r1, {r13, r14}^        @ into the system bank
    nop
    msr cpsr_c, r4               @ back to system mode
    mov r0, lr                   @ 0x55
    ldr r1, [r8]
    ldr r2, [r8, #4]
    sub r1, r1, r6               @ 0: the stored sp was the system sp
    mov sp, r6
    pop {r4-r7, pc}
    .size user_bank, .-user_bank
