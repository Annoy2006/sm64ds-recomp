@ Scene hooks (tests/asm/runtime/scenes_overrides.txt): the runtime sees the object in r0 at the start of
@ dScene_c::BeforeBehavior, then the game's own code runs as before. Two "scenes" with vtables (data
@ symbols _ZTV...) run frames: A twice, then B. Results go to RESULTS (checked by
@ tests/runtime_asm_test.py), the scene names the runtime saw come after them.
    .syntax unified
    .text
    .arm

    .set RESULTS, 0x02200000

    .global entry
    .type entry, %function
entry:
    push {r4, lr}
    ldr r0, =object_a
    bl _ZN8dScene_c14BeforeBehaviorEv
    ldr r0, =object_a
    bl _ZN8dScene_c14BeforeBehaviorEv
    ldr r0, =object_b
    bl _ZN8dScene_c14BeforeBehaviorEv
    mov r4, r0
    ldr r1, =RESULTS
    ldr r2, =counter
    ldr r2, [r2]
    str r2, [r1]            @ how often the game's code ran: 3
    ldr r3, =object_b
    sub r3, r4, r3
    str r3, [r1, #4]        @ its result (this + 0) as the game's code left it: 0
    ldr r3, =0x600DF00D
    str r3, [r1, #8]
    pop {r4, pc}
    .ltorg
    .size entry, .-entry

    .global _ZN8dScene_c14BeforeBehaviorEv
    .type _ZN8dScene_c14BeforeBehaviorEv, %function
_ZN8dScene_c14BeforeBehaviorEv:
    ldr r1, =counter
    ldr r2, [r1]
    add r2, r2, #1
    str r2, [r1]
    bx lr
    .ltorg
    .size _ZN8dScene_c14BeforeBehaviorEv, .-_ZN8dScene_c14BeforeBehaviorEv

    .balign 4
    .global _ZTV8SceneA_c
    .type _ZTV8SceneA_c, %object
_ZTV8SceneA_c:
    .word 0, 0, 0x11111111, 0x22222222
    .size _ZTV8SceneA_c, 16
    .global _ZTVN8SceneB_c5sub_cE
    .type _ZTVN8SceneB_c5sub_cE, %object
_ZTVN8SceneB_c5sub_cE:
    .word 0, 0, 0x33333333, 0x44444444
    .size _ZTVN8SceneB_c5sub_cE, 16
object_a:
    .word _ZTV8SceneA_c + 8
object_b:
    .word _ZTVN8SceneB_c5sub_cE + 8
counter:
    .word 0
