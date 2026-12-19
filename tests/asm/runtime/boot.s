@ A small program that uses the runtime the way a NitroSDK game's start-up does: CP15 DTCM set-up, an IRQ
@ stack and handler (DTCM+0x3FFC), VBlank and timer interrupts, a busy loop on a counter the handler
@ increments, BIOS waits from ARM and Thumb code, divider, square root and DMA. Results go to RESULTS
@ (checked by tests/runtime_asm_test.py).
    .syntax unified
    .text
    .arm

    .set IO, 0x04000000
    .set DTCM, 0x027E0000
    .set RESULTS, 0x02200000
    .set VARS, 0x02100000        @ +0 VBlank count, +4 timer count

    .macro FUNC name
    .global \name
    .type \name, %function
\name:
    .endm
    .macro ENDF name
    .size \name, . - \name
    .endm

    .p2align 2
FUNC entry
    push {r4-r11, lr}
    ldr r0, =(DTCM | (5 << 1))       @ DTCM 16 KiB at 0x027E0000
    mcr p15, 0, r0, c9, c1, 0
    mrs r0, cpsr
    bic r1, r0, #0x1F
    orr r1, r1, #0x92                @ IRQ mode, IRQs off
    msr cpsr_c, r1
    ldr sp, =(DTCM + 0x3F00)
    msr cpsr_c, r0                   @ back to system mode
    ldr r0, =(DTCM + 0x3FFC)
    ldr r1, =irq_handler
    str r1, [r0]
    ldr r4, =IO
    mov r0, #8
    strh r0, [r4, #4]                @ DISPSTAT: VBlank IRQ
    mov r0, #9
    str r0, [r4, #0x210]             @ IE: VBlank, timer 0
    mov r0, #1
    str r0, [r4, #0x208]             @ IME
    mrs r0, cpsr
    bic r0, r0, #0x80                @ IRQs on
    msr cpsr_c, r0

    ldr r5, =VARS
1:  ldr r0, [r5]                     @ busy loop: only interrupts at poll points end it
    cmp r0, #3
    blt 1b

    swi 0x050000                     @ VBlankIntrWait (ARM)
    ldr r6, =RESULTS
    ldrh r0, [r4, #6]
    str r0, [r6, #0]                 @ VCOUNT right after the wait: 192
    ldr r0, =thumb_wait              @ the linker sets bit 0 for Thumb functions
    blx r0                           @ VBlankIntrWait (Thumb)
    ldr r0, [r5]
    str r0, [r6, #4]                 @ VBlank count: 5

    add r7, r4, #0x280               @ divider: 1000 / -7 (32 bit)
    mov r0, #0
    strh r0, [r7]
    ldr r0, =1000
    str r0, [r7, #0x10]
    mvn r0, #6
    str r0, [r7, #0x18]
    ldr r0, [r7, #0x20]
    str r0, [r6, #8]                 @ quotient -142
    ldr r0, [r7, #0x28]
    str r0, [r6, #12]                @ remainder 6
    mov r0, #0                       @ square root of 1000000 (32 bit)
    strh r0, [r7, #0x30]
    ldr r0, =1000000
    str r0, [r7, #0x38]
    ldr r0, [r7, #0x34]
    str r0, [r6, #16]                @ 1000

    ldr r0, =source_words            @ DMA 3: 4 words, immediate
    str r0, [r4, #0xD4]
    add r0, r6, #0x40
    str r0, [r4, #0xD8]
    ldr r0, =0x84000004
    str r0, [r4, #0xDC]
    ldr r0, [r6, #0x4C]
    str r0, [r6, #20]                @ last word copied: 0x44444444

    add r8, r4, #0x100               @ timer 0: reload 0, prescaler 64, IRQ: overflow every 65536*64 cycles
    mov r0, #0
    strh r0, [r8]
    mov r0, #0xC1
    strh r0, [r8, #2]
    mov r0, #1
    mov r1, #8
    swi 0x040000                     @ IntrWait(1, timer 0)
    swi 0x040000                     @ again: second overflow
    ldr r0, [r5, #4]
    str r0, [r6, #24]                @ timer count 2
    ldr r0, [r5]
    str r0, [r6, #28]                @ VBlanks meanwhile: more than 5

    ldr r0, =0x600DF00D
    str r0, [r6, #32]
    pop {r4-r11, pc}
    .ltorg
ENDF entry

FUNC irq_handler                     @ as the SDK's handler: acknowledge, set the BIOS check flags, count
    ldr r0, =IO
    ldr r1, [r0, #0x210]
    ldr r2, [r0, #0x214]
    and r1, r1, r2
    str r1, [r0, #0x214]
    ldr r3, =(DTCM + 0x3FF8)
    ldr r2, [r3]
    orr r2, r2, r1
    str r2, [r3]
    ldr r3, =VARS
    tst r1, #1
    ldrne r2, [r3]
    addne r2, r2, #1
    strne r2, [r3]
    tst r1, #8
    ldrne r2, [r3, #4]
    addne r2, r2, #1
    strne r2, [r3, #4]
    bx lr
    .ltorg
ENDF irq_handler

    .thumb
    .p2align 1
    .thumb_func
FUNC thumb_wait
    push {r4, lr}
    swi 5                            @ VBlankIntrWait (Thumb)
    pop {r4, pc}
ENDF thumb_wait

    .p2align 2
source_words:
    .word 0x11111111, 0x22222222, 0x33333333, 0x44444444
