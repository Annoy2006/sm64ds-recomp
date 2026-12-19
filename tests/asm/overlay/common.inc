@ Shared macros for the overlay test modules (tests/difftest.py, suite "overlay").
@
@ Naming conventions read by difftest.py:
@   global functions (FUNC ... ENDF)  -> dsd symbols, kind:function
@   E_<name>                          -> dsd label (an entry point only data refers to)
@   R_<dest>_<n>  before a BL/B       -> relocation kind:arm_call/thumb_call/arm_branch
@   RL_<dest>_<n> before a .word      -> relocation kind:load
@   <dest>: main, itcm, ov2 (overlay(2)), ov01 (overlays(0,1))
@ Other modules' functions are referenced by name; difftest.py links with their addresses.

    .syntax unified

    .macro FUNC name
    .global \name
    .type \name, %function
\name:
    .endm

    .macro ENDF name
    .size \name, . - \name
    .endm
