@ After hooks (tests/asm/runtime/after_overrides.txt): the runtime's function runs after the game's code,
@ when the function returns, and sees the registers as that code left them. Both game functions return
@ another object in r0 than they got: the after hook sees the returned one, the entry hook the one passed
@ in. A call through a register goes through the hook as well. The scenes the runtime saw, in order:
@ B (after F1), A (entry of F2), C (after F2), B (after F1 called through r3).
    .syntax unified
    .text
    .arm

    .set RESULTS, 0x02200000

    .global entry
    .type entry, %function
entry:
    push {r4-r6, lr}
    ldr r0, =object_a
    bl _ZN8dScene_c14BeforeBehaviorEv
    mov r4, r0                  @ F1's result: object_b
    ldr r0, =object_a
    bl _ZN11dScMgBase_c14BeforeBehaviorEv
    mov r5, r0                  @ F2's result: object_c
    ldr r0, =object_a
    ldr r3, =_ZN8dScene_c14BeforeBehaviorEv
    blx r3
    mov r6, r0                  @ F1's result again: object_b
    ldr r1, =RESULTS
    ldr r2, =counter
    ldr r2, [r2]
    str r2, [r1]                @ how often the game's code ran: 3
    ldr r3, =object_b
    sub r2, r4, r3
    str r2, [r1, #4]            @ 0
    ldr r3, =object_c
    sub r2, r5, r3
    str r2, [r1, #8]            @ 0
    ldr r3, =object_b
    sub r2, r6, r3
    str r2, [r1, #12]           @ 0
    ldr r3, =0x600DF00D
    str r3, [r1, #16]
    pop {r4-r6, pc}
    .ltorg
    .size entry, .-entry

    @ F1: counts, returns object_b.
    .global _ZN8dScene_c14BeforeBehaviorEv
    .type _ZN8dScene_c14BeforeBehaviorEv, %function
_ZN8dScene_c14BeforeBehaviorEv:
    ldr r1, =counter
    ldr r2, [r1]
    add r2, r2, #1
    str r2, [r1]
    ldr r0, =object_b
    bx lr
    .ltorg
    .size _ZN8dScene_c14BeforeBehaviorEv, .-_ZN8dScene_c14BeforeBehaviorEv

    @ F2: counts, returns object_c (through the stack, as compiled code does).
    .global _ZN11dScMgBase_c14BeforeBehaviorEv
    .type _ZN11dScMgBase_c14BeforeBehaviorEv, %function
_ZN11dScMgBase_c14BeforeBehaviorEv:
    push {r4, lr}
    ldr r1, =counter
    ldr r2, [r1]
    add r2, r2, #1
    str r2, [r1]
    ldr r0, =object_c
    pop {r4, pc}
    .ltorg
    .size _ZN11dScMgBase_c14BeforeBehaviorEv, .-_ZN11dScMgBase_c14BeforeBehaviorEv

    .balign 4
    .global _ZTV8SceneA_c
    .type _ZTV8SceneA_c, %object
_ZTV8SceneA_c:
    .word 0, 0, 0x11111111, 0x22222222
    .size _ZTV8SceneA_c, 16
    .global _ZTV8SceneB_c
    .type _ZTV8SceneB_c, %object
_ZTV8SceneB_c:
    .word 0, 0, 0x33333333, 0x44444444
    .size _ZTV8SceneB_c, 16
    .global _ZTV8SceneC_c
    .type _ZTV8SceneC_c, %object
_ZTV8SceneC_c:
    .word 0, 0, 0x55555555, 0x66666666
    .size _ZTV8SceneC_c, 16
object_a:
    .word _ZTV8SceneA_c + 8
object_b:
    .word _ZTV8SceneB_c + 8
object_c:
    .word _ZTV8SceneC_c + 8
counter:
    .word 0
