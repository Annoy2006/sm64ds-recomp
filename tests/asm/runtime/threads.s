@ A miniature of the NitroSDK's threads: OS_RescheduleThread-style switching through ARMSaveContext /
@ ARMRestoreContext (replaced by the runtime, tests/asm/runtime/overrides.txt), and a preemptive switch at
@ the end of the IRQ handler that exchanges the BIOS stack frame and the user-bank sp/lr, as the SDK's
@ OS_IrqHandler_ThreadSwitch does. As in the SDK, the switch is reached as the return address the IRQ
@ handler gives the interrupt source's handler (ldr lr, =switch; bx r0). Three threads (one in Thumb):
@ first they take turns, then a timer interrupt preempts their endless loops. Results go to RESULTS
@ (checked by tests/runtime_asm_test.py).
    .syntax unified
    .text
    .arm

    .set IO, 0x04000000
    .set DTCM, 0x027E0000
    .set RESULTS, 0x02200000
    .set VARS, 0x02100000   @ +0 current, +4 need_resched, +8 log index, +C/10/14 counters 1/2/0,
                            @ +18 phase, +1C IRQ count, +40 log
    .set T0, 0x02101000     @ thread: OSContext (0x64 bytes: registers, divider context), +0x70 next
    .set T1, 0x02101100
    .set T2, 0x02101200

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
    msr cpsr_c, #0x1F                @ system mode, CPSR IRQs on (IME stays 0 for now)
    ldr r0, =(DTCM | (5 << 1))
    mcr p15, 0, r0, c9, c1, 0
    msr cpsr_c, #0x92
    ldr sp, =(DTCM + 0x3F00)         @ IRQ stack
    msr cpsr_c, #0x1F
    ldr r0, =(DTCM + 0x3FFC)
    ldr r1, =irq_handler
    str r1, [r0]

    ldr r0, =T0                      @ ring T0 -> T1 -> T2 -> T0, T0 runs
    ldr r1, =T1
    ldr r2, =T2
    str r1, [r0, #0x70]
    str r2, [r1, #0x70]
    str r0, [r2, #0x70]
    ldr r5, =VARS
    str r0, [r5]
    ldr r0, =T1
    ldr r1, =thread1
    ldr r2, =0x02110000
    bl create_thread
    ldr r0, =T2
    ldr r1, =thread2                 @ Thumb
    ldr r2, =0x02120000
    bl create_thread

    mov r6, #5                       @ phase 0: five rounds of taking turns
1:  mov r0, #0
    bl log_id
    bl reschedule
    subs r6, r6, #1
    bne 1b

    mov r0, #1                       @ phase 1: preemption by timer 0
    str r0, [r5, #0x18]
    ldr r4, =IO
    mov r0, #8
    str r0, [r4, #0x210]             @ IE: timer 0
    add r8, r4, #0x100
    ldr r0, =0xF000
    strh r0, [r8]
    mov r0, #0xC0
    strh r0, [r8, #2]                @ every 4096 cycles
    mov r0, #1
    str r0, [r4, #0x208]             @ IME
    ldr r3, =1000
2:  ldr r0, [r5, #0x14]
    add r0, r0, #1
    str r0, [r5, #0x14]
    ldr r1, [r5, #0x0C]
    ldr r2, [r5, #0x10]
    cmp r1, r3
    blt 2b
    cmp r2, r3
    blt 2b
    msr cpsr_c, #0x9F                @ IRQs off, timer off
    mov r0, #0
    strh r0, [r8, #2]

    ldr r6, =RESULTS
    ldr r0, [r5, #0x40]
    str r0, [r6, #0]
    ldr r0, [r5, #0x44]
    str r0, [r6, #4]
    ldr r0, [r5, #0x48]
    str r0, [r6, #8]
    ldr r0, [r5, #0x4C]
    str r0, [r6, #12]
    ldr r0, [r5, #0x0C]
    str r0, [r6, #16]
    ldr r0, [r5, #0x10]
    str r0, [r6, #20]
    ldr r0, [r5, #0x14]
    str r0, [r6, #24]
    ldr r0, [r5, #0x1C]
    str r0, [r6, #28]
    ldr r0, =0x600DF00D
    str r0, [r6, #32]
    pop {r4-r11, pc}
    .ltorg
ENDF entry

FUNC log_id                          @ log[index++] = r0
    ldr r1, =VARS
    ldr r2, [r1, #8]
    add r3, r1, #0x40
    strb r0, [r3, r2]
    add r2, r2, #1
    str r2, [r1, #8]
    bx lr
    .ltorg
ENDF log_id

FUNC reschedule                      @ as OS_RescheduleThread
    push {r4, r5, lr}
    ldr r5, =VARS
    ldr r4, [r5]
    mov r0, r4
    bl ARMSaveContext
    cmp r0, #0
    bne 9f                           @ continued later: return
    ldr r0, [r4, #0x70]
    str r0, [r5]
    bl ARMRestoreContext             @ does not return
9:  pop {r4, r5, pc}
    .ltorg
ENDF reschedule

FUNC create_thread                   @ r0 thread, r1 function, r2 stack top (as OS_InitContext)
    mov r3, #0x1F
    tst r1, #1
    orrne r3, r3, #0x20
    str r3, [r0, #0x00]
    add r3, r1, #4
    str r3, [r0, #0x40]
    str r2, [r0, #0x38]
    ldr r3, =exit_thread
    str r3, [r0, #0x3C]
    mov r3, #0
    str r3, [r0, #0x04]
    str r3, [r0, #0x44]
    bx lr
    .ltorg
ENDF create_thread

FUNC exit_thread
    b exit_thread
ENDF exit_thread

FUNC thread1
1:  mov r0, #1
    bl log_id
    bl reschedule
    ldr r1, =VARS
    ldr r0, [r1, #0x18]
    cmp r0, #0
    beq 1b
2:  ldr r0, [r1, #0x0C]              @ endless loop: only preemption leaves it
    add r0, r0, #1
    str r0, [r1, #0x0C]
    b 2b
    .ltorg
ENDF thread1

@ The SDK's OS_SaveContext / OS_LoadContext (here only for completeness: the runtime replaces them).
FUNC ARMSaveContext
    add r1, r0, #4
    mrs r2, cpsr
    str r2, [r0]
    mov r0, #1
    stmia r1, {r0-r14}
    add r0, pc, #8
    str r0, [r1, #0x3C]
    mov r0, #0
    bx lr
ENDF ARMSaveContext

FUNC ARMRestoreContext
    msr cpsr_c, #0xD3
    ldr r1, [r0], #4
    msr spsr_fsxc, r1
    ldr lr, [r0, #0x3C]
    ldmia r0, {r0-r14}^
    nop
    subs pc, lr, #4
ENDF ARMRestoreContext

FUNC irq_handler                     @ as the SDK's OS_IrqHandler: calls the handler of the lowest pending
    stmfd sp!, {lr}                  @ source from a table with lr = irq_thread_switch (ldr lr, =X; bx r0),
    ldr r12, =IO                     @ which returns through the lr pushed here
    ldr r1, [r12, #0x210]
    ldr r2, [r12, #0x214]
    ands r1, r1, r2
    ldmfdeq sp!, {pc}
    rsb r2, r1, #0
    and r1, r1, r2                   @ lowest pending source
    str r1, [r12, #0x214]
    ldr r3, =(DTCM + 0x3FF8)
    ldr r2, [r3]
    orr r2, r2, r1
    str r2, [r3]
    clz r3, r1
    rsb r3, r3, #31
    ldr r1, =irq_table
    ldr r0, [r1, r3, lsl #2]
    ldr lr, =irq_thread_switch
    bx r0
    .ltorg
ENDF irq_handler

FUNC irq_none
    bx lr
ENDF irq_none

FUNC timer0_handler
    ldr r3, =VARS
    ldr r2, [r3, #0x1C]
    add r2, r2, #1
    str r2, [r3, #0x1C]
    mov r2, #1
    str r2, [r3, #4]                 @ need_resched
    bx lr
    .ltorg
ENDF timer0_handler

    .p2align 2
irq_table:
    .word irq_none, irq_none, irq_none, timer0_handler
    .rept 28
    .word irq_none
    .endr

FUNC irq_thread_switch               @ IRQ mode; sp: lr of irq_handler, BIOS frame r0-r3, r12, lr (= PC + 4)
    ldr r12, =VARS
    ldr r0, [r12, #4]
    cmp r0, #0
    ldmfdeq sp!, {pc}
    mov r0, #0
    str r0, [r12, #4]
    ldr r1, [r12]                    @ current
    ldr r0, [r1, #0x70]              @ next
    str r0, [r12]
    mrs r2, spsr                     @ save the interrupted thread
    str r2, [r1, #0x00]
    ldr r2, [sp, #4]
    str r2, [r1, #0x04]
    ldr r2, [sp, #8]
    str r2, [r1, #0x08]
    ldr r2, [sp, #12]
    str r2, [r1, #0x0C]
    ldr r2, [sp, #16]
    str r2, [r1, #0x10]
    add r2, r1, #0x14
    stmia r2, {r4-r11}
    ldr r2, [sp, #20]
    str r2, [r1, #0x34]
    add r2, r1, #0x38
    stmia r2, {r13, r14}^
    ldr r2, [sp, #24]
    str r2, [r1, #0x40]
    ldr r2, [r0, #0x00]              @ load the next one into the frame and the user bank
    msr spsr_fsxc, r2
    ldr r2, [r0, #0x04]
    str r2, [sp, #4]
    ldr r2, [r0, #0x08]
    str r2, [sp, #8]
    ldr r2, [r0, #0x0C]
    str r2, [sp, #12]
    ldr r2, [r0, #0x10]
    str r2, [sp, #16]
    ldr r2, [r0, #0x34]
    str r2, [sp, #20]
    ldr r2, [r0, #0x40]
    str r2, [sp, #24]
    add r2, r0, #0x14
    ldmia r2, {r4-r11}
    add r2, r0, #0x38
    ldmia r2, {r13, r14}^
    nop
    ldmfd sp!, {pc}
    .ltorg
ENDF irq_thread_switch

    .thumb
    .p2align 1
    .thumb_func
FUNC thread2
1:  movs r0, #2
    bl log_id
    bl reschedule
    ldr r1, =VARS
    ldr r0, [r1, #0x18]
    cmp r0, #0
    beq 1b
2:  ldr r0, [r1, #0x10]
    adds r0, #1
    str r0, [r1, #0x10]
    b 2b
    .p2align 2
    .ltorg
ENDF thread2
