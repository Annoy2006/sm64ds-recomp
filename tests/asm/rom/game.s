@ A stand-in "game" for the ROM boot test (tests/rom_boot_test.py): it is put into a small .nds file and
@ started the way the real game is (firmware boot, ARM9 entry), and does what a NitroSDK game's start-up
@ asks of the hardware and the ARM7: the PXI handshake (PXI_InitFifo), a clock request, card reads by CPU
@ and by DMA, the chip ID, save memory through the ARM7's CARD service, sound command lists and alarms.
@ Results go to RESULTS.
    .syntax unified
    .text
    .arm

    .set IO, 0x04000000
    .set RESULTS, 0x02200000
    .set BUF, 0x02100000
    .set CARD_DATA, 0x04100010
    .set PXI_RECV, 0x04100000

    .macro FUNC name
    .global \name
    .type \name, %function
\name:
    .endm
    .macro ENDF name
    .size \name, . - \name
    .endm

@ The secure area: the ID the firmware leaves after decrypting it, a marker, zeros up to the entry point.
secure_area:
    .word 0xE7FFDEFF, 0xE7FFDEFF, 0, 0
    .word 0x5EC0DE01
    .space 0x800 - 20

    .p2align 2
FUNC entry
    ldr sp, =0x02300000
    ldr r4, =IO
    add r11, r4, #0x100              @ for halfword accesses above 0xFF
    ldr r10, =RESULTS

    @ Both screens a known color for the screenshot check: engine A on top with a red backdrop and the 3D
    @ layer (a green triangle) on BG0, engine B below with a blue backdrop (display mode 1).
    ldr r0, =0x820F
    str r0, [r4, #0x304]             @ POWCNT1: LCDs, engines A and B, 3D engines, A on the top screen
    mov r0, #0x10000
    add r1, r4, #0x1000
    str r0, [r1]                     @ DISPCNT B: no layers
    ldr r0, =0x10108
    str r0, [r4]                     @ DISPCNT A: BG0 on, BG0 is 3D
    mov r1, #0x05000000
    ldr r0, =0x001F
    strh r0, [r1]                    @ engine A backdrop: red
    ldr r0, =0x7C00
    add r1, r1, #0x400
    strh r0, [r1]                    @ engine B backdrop: blue

    bl draw_3d

    ldr r0, =secure_area             @ 0, 1: secure area as loaded
    ldr r1, [r0]
    str r1, [r10, #0]
    ldr r1, [r0, #16]
    str r1, [r10, #4]
    ldr r0, =0x027FFE0C              @ 2: game code in the header copy
    ldr r0, [r0]
    str r0, [r10, #8]

    @ PXI_InitFifo: enable the FIFO, then echo the ARM7's sync value until it reached 0 (after more than 4 rounds).
    ldr r0, =0xC408
    strh r0, [r11, #0x84]
    mov r5, #0
1:  ldrh r0, [r11, #0x80]
    and r0, r0, #15
    lsl r1, r0, #8
    strh r1, [r11, #0x80]
    cmp r0, #0
    bne 2f
    cmp r5, #4
    bgt 3f
2:  ldr r2, =1000
4:  ldrh r1, [r11, #0x80]
    and r1, r1, #15
    cmp r1, r0
    bne 5f
    subs r2, r2, #1
    bne 4b
    mov r5, #0                       @ timeout: start over (the real ARM7 is slower to answer)
5:  add r5, r5, #1
    b 1b
3:  str r5, [r10, #12]               @ 3: rounds of the handshake
    ldr r0, =0x027FFF8C
    ldr r0, [r0]
    str r0, [r10, #16]               @ 4: PXI tags the ARM7 serves

    ldr r0, =(5 | (0x1000 << 6))     @ RTC: read date and time
    str r0, [r4, #0x188]
    bl recv_word
    str r0, [r10, #20]               @ 5: RTC reply
    ldr r0, =0x027FFDE8
    ldr r0, [r0]
    str r0, [r10, #24]               @ 6: date (BCD)

    @ Card read by the CPU: 0x200 bytes from ROM offset 0x10000.
    ldr r0, =0x8000
    strh r0, [r11, #0xa0]            @ AUXSPICNT: slot enabled, ROM mode
    ldr r0, =0x000100B7              @ B7 00 01 00 00 ...
    str r0, [r4, #0x1A8]
    mov r0, #0
    str r0, [r4, #0x1AC]
    ldr r0, =0xA1000000              @ start, reset released, 0x200 bytes
    str r0, [r4, #0x1A4]
    mov r6, #0
    mov r7, #0
    ldr r8, =BUF
    ldr r9, =CARD_DATA
1:  ldr r0, [r4, #0x1A4]
    tst r0, #0x80000000
    beq 2f
    tst r0, #0x800000
    beq 1b
    ldr r0, [r9]
    str r0, [r8], #4
    add r6, r6, r0
    add r7, r7, #1
    b 1b
2:  str r6, [r10, #28]               @ 7: sum of the words
    str r7, [r10, #32]               @ 8: words read

    @ Card read by DMA 3 (card mode, one word per request, repeating), done when IF bit 19 is set.
    ldr r0, =0xC000
    strh r0, [r11, #0xa0]            @ AUXSPICNT: IRQ when the transfer is done
    mov r0, #(1 << 19)
    str r0, [r4, #0x214]             @ acknowledge an old card IRQ
    ldr r0, =CARD_DATA
    str r0, [r4, #0xD4]
    ldr r0, =(BUF + 0x400)
    str r0, [r4, #0xD8]
    ldr r0, =0xAF000001              @ enable, card, 32 bit, repeat, source fixed, 1 word
    str r0, [r4, #0xDC]
    ldr r0, =0x020100B7              @ B7 00 01 02 00 ...: ROM offset 0x10200
    str r0, [r4, #0x1A8]
    mov r0, #0
    str r0, [r4, #0x1AC]
    ldr r0, =0xA1000000
    str r0, [r4, #0x1A4]
1:  ldr r0, [r4, #0x214]
    tst r0, #(1 << 19)
    beq 1b
    mov r0, #0
    str r0, [r4, #0xDC]              @ stop the DMA
    ldr r8, =(BUF + 0x400)
    mov r6, #0
    mov r7, #128
1:  ldr r0, [r8], #4
    add r6, r6, r0
    subs r7, r7, #1
    bne 1b
    str r6, [r10, #36]               @ 9: sum of the words
    ldr r0, [r4, #0x1A4]
    str r0, [r10, #40]               @ 10: ROMCTRL afterwards (not busy)

    @ Chip ID (B8, 4 bytes).
    ldr r0, =0x8000
    strh r0, [r11, #0xa0]
    mov r0, #0xB8
    str r0, [r4, #0x1A8]
    mov r0, #0
    str r0, [r4, #0x1AC]
    ldr r0, =0xA7000000
    str r0, [r4, #0x1A4]
1:  ldr r0, [r4, #0x1A4]
    tst r0, #0x800000
    beq 1b
    ldr r0, [r9]
    str r0, [r10, #44]               @ 11: chip ID from the card
    ldr r0, =0x027FFC00
    ldr r0, [r0]
    str r0, [r10, #48]               @ 12: chip ID the firmware stored

    @ Save memory through the ARM7 (CARD requests, tag 11 with the flag bit), 512-byte EEPROM.
    ldr r8, =(BUF + 0x800)           @ CARDiCommandArg
    mvn r0, #0
    str r0, [r8, #0]
    ldr r0, =(1 | (9 << 8))
    str r0, [r8, #4]
    ldr r0, =(11 | 0x20)             @ CARD_REQ_INIT, then the block's address
    str r0, [r4, #0x188]
    ldr r0, =(11 | 0x20)
    orr r0, r0, r8, lsl #6
    str r0, [r4, #0x188]
    bl recv_word
    str r0, [r10, #52]               @ 13: reply
    ldr r0, [r8, #0]
    str r0, [r10, #56]               @ 14: result of INIT
    mov r0, #0x10                    @ read 16 bytes at 0x10 (what an earlier run saved)
    str r0, [r8, #0xC]
    ldr r0, =(BUF + 0xA40)
    str r0, [r8, #0x10]
    mov r0, #16
    str r0, [r8, #0x14]
    ldr r0, =(11 | 0x20 | (6 << 6))
    str r0, [r4, #0x188]
    bl recv_word
    ldr r0, =(BUF + 0xA40)
    ldr r0, [r0]
    str r0, [r10, #60]               @ 15: first word before writing
    ldr r0, =(BUF + 0x900)           @ write 16 bytes to 0x10
    ldr r1, =0x11223344
    str r1, [r0, #0]
    ldr r1, =0x55667788
    str r1, [r0, #4]
    ldr r1, =0x99AABBCC
    str r1, [r0, #8]
    ldr r1, =0xDDEEFF00
    str r1, [r0, #12]
    str r0, [r8, #0xC]
    mov r0, #0x10
    str r0, [r8, #0x10]
    ldr r0, =(11 | 0x20 | (7 << 6))
    str r0, [r4, #0x188]
    bl recv_word
    ldr r0, [r8, #0]
    str r0, [r10, #64]               @ 16: result of the write
    mov r0, #0x10                    @ read them back
    str r0, [r8, #0xC]
    ldr r0, =(BUF + 0xA00)
    str r0, [r8, #0x10]
    ldr r0, =(11 | 0x20 | (6 << 6))
    str r0, [r4, #0x188]
    bl recv_word
    ldr r0, =(BUF + 0xA00)
    ldr r1, [r0, #0]
    str r1, [r10, #68]               @ 17: first word read back
    ldr r1, [r0, #12]
    str r1, [r10, #72]               @ 18: last word read back

    @ Sound: a list that sets the shared work, then an alarm every 1000 ticks.
    ldr r8, =(BUF + 0xB00)
    mov r0, #0
    str r0, [r8, #0]                 @ node: next, id 29 (SHARED_WORK), a0 = work
    mov r0, #29
    str r0, [r8, #4]
    ldr r0, =(BUF + 0xC00)
    str r0, [r8, #8]
    mov r0, #7
    orr r0, r0, r8, lsl #6
    str r0, [r4, #0x188]
    ldr r0, =(BUF + 0xC00)
    ldr r0, [r0]
    str r0, [r10, #76]               @ 19: finishCommandTag after one list
    add r8, r8, #0x20                @ SETUP_ALARM 2 (tick 1000, period 1000, id 0x55), then START_TIMER
    add r0, r8, #0x20
    str r0, [r8, #0]
    mov r0, #18
    str r0, [r8, #4]
    mov r0, #2
    str r0, [r8, #8]
    ldr r0, =1000
    str r0, [r8, #12]
    str r0, [r8, #16]
    mov r0, #0x55
    str r0, [r8, #20]
    add r1, r8, #0x20
    mov r0, #0
    str r0, [r1, #0]
    mov r0, #12
    str r0, [r1, #4]
    mov r0, #0
    str r0, [r1, #8]
    str r0, [r1, #12]
    mov r0, #(1 << 2)
    str r0, [r1, #16]
    mov r0, #7
    orr r0, r0, r8, lsl #6
    str r0, [r4, #0x188]
    ldr r0, =(BUF + 0xC00)
    ldr r0, [r0]
    str r0, [r10, #80]               @ 20: finishCommandTag after two lists
    bl recv_word
    str r0, [r10, #84]               @ 21: first alarm message
    bl recv_word
    bl recv_word
    str r0, [r10, #88]               @ 22: third alarm message

    @ A third list: START_SEQ (id 0): player 0 plays snd_seq with snd_bank (the test checks the WAV file).
    ldr r8, =(BUF + 0xB60)
    mov r0, #0
    str r0, [r8, #0]                 @ next
    str r0, [r8, #4]                 @ id 0
    str r0, [r8, #8]                 @ player 0
    ldr r0, =snd_seq
    str r0, [r8, #12]
    mov r0, #0
    str r0, [r8, #16]                @ offset 0
    ldr r0, =snd_bank
    str r0, [r8, #20]
    mov r0, #7
    orr r0, r0, r8, lsl #6
    str r0, [r4, #0x188]

    @ What the ARM7 keeps in shared RAM: VBlank counter, X/Y buttons; the firmware's user settings.
    ldr r8, =0x027FFC3C
    ldr r5, [r8]
1:  ldr r0, [r8]
    cmp r0, r5
    beq 1b
    sub r0, r0, r5
    str r0, [r10, #92]               @ 23: counter step
    ldr r0, =0x027FFFA8
    ldrh r0, [r0]
    str r0, [r10, #96]               @ 24: X/Y buttons (none pressed)
    ldr r0, =0x027FFCE4
    ldrh r0, [r0]
    str r0, [r10, #100]              @ 25: language and backlight
    ldr r0, =0x027FFCF4
    ldr r0, [r0]
    str r0, [r10, #104]              @ 26: MAC address, first 4 bytes

    @ A callback address the game computes itself (into the middle of a function) and calls through a
    @ register: no symbol, relocation or direct branch names it, so only a learned entry makes it callable.
    adr r0, helper_mid
    blx r0
    str r0, [r10, #108]              @ 27: value from the learned entry

    ldr r0, =0x600DF00D
    str r0, [r10, #112]              @ 28: end marker

    @ Input at frame 30 (the test holds A, Right and Y from frame 25 to 34 in one run).
    ldr r8, =0x027FFC3C
1:  ldr r0, [r8]
    cmp r0, #30
    blo 1b
    ldrh r0, [r11, #0x30]
    str r0, [r10, #116]              @ 29: KEYINPUT
    ldr r0, =0x027FFFA8
    ldrh r0, [r0]
    str r0, [r10, #120]              @ 30: X/Y buttons
    bl idle
ENDF entry

@ The end: a loop in a called function, so that the stack holds a return address (the host's guess at
@ the call chain when nothing changes any more).
FUNC idle
    push {r4, lr}
1:  b 1b                             @ the host stops after its frame limit
ENDF idle

FUNC helper_with_mid
    mov r0, #0x11
    bx lr
helper_mid:
    ldr r0, =0x1EA4ED00
    bx lr
ENDF helper_with_mid

@ Waits for a word in the receive FIFO.
FUNC recv_word
1:  ldrh r1, [r11, #0x84]
    tst r1, #0x100
    bne 1b
    ldr r1, =PXI_RECV
    ldr r0, [r1]
    bx lr
ENDF recv_word
    .ltorg

@ A green triangle through the 3D engine, from clip (-0.5, -0.5), (0.5, -0.5), (0, 0.5): on the screen
@ (64, 144), (192, 144), (128, 48). Set-up through the command ports, the triangle as packed GXFIFO words.
    .p2align 2
FUNC draw_3d
    ldr r1, =0x04000400
    mov r0, #0
    str r0, [r4, #0x60]              @ DISP3DCNT
    ldr r2, =0x04000350
    str r0, [r2]                     @ clear color: transparent
    ldr r0, =0x7FFF
    str r0, [r2, #4]                 @ clear depth: far
    mov r0, #0
    str r0, [r1, #0x40]              @ MTX_MODE projection
    str r0, [r1, #0x54]              @ MTX_IDENTITY
    mov r0, #2
    str r0, [r1, #0x40]              @ MTX_MODE position and vector
    str r0, [r1, #0x54]              @ MTX_IDENTITY
    ldr r0, =0xBFFF0000
    str r0, [r1, #0x180]             @ VIEWPORT 0,0 - 255,191
    ldr r0, =0x001F00C0
    str r0, [r1, #0xA4]              @ POLYGON_ATTR: alpha 31, both sides
    adr r2, gx_words
    ldr r3, =(gx_words_end - gx_words) / 4
1:  ldr r0, [r2], #4
    str r0, [r1]                     @ GXFIFO
    subs r3, r3, #1
    bne 1b
    bx lr
gx_words:
    .word 0x23232040                 @ BEGIN_VTXS, COLOR, VTX_16, VTX_16
    .word 0                          @ triangles
    .word 0x03E0                     @ green
    .word 0xF800F800, 0              @ (-0.5, -0.5, 0)
    .word 0xF8000800, 0              @ (0.5, -0.5, 0)
    .word 0x00504123                 @ VTX_16, END_VTXS, SWAP_BUFFERS
    .word 0x08000000, 0              @ (0, 0.5, 0)
    .word 0                          @ SWAP_BUFFERS parameter
gx_words_end:
ENDF draw_3d

@ Sound data as the SDK has it in main RAM: a wave archive (SWAR) with one wave, a bank (SBNK) with one
@ instrument playing it at key 60, a sequence (SSEQ data): instrument 0, key 60 for 48 ticks, end.
    .p2align 2
snd_arc:
    .space 0x38
    .word 1                          @ waves
    .word snd_wave - snd_arc         @ offset of wave 0
snd_wave:
    .byte 0, 1                       @ PCM8, looping
    .hword 32728, 512, 0             @ rate, timer (512: 32728 Hz), loop start (words)
    .word 4                          @ loop length (words): 16 samples
    .byte 0x40, 0x40, 0x40, 0x40, 0x40, 0x40, 0x40, 0x40
    .byte 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0
snd_bank:
    .space 0x18
    .word snd_arc, 0, 0, 0, 0, 0, 0, 0   @ wave archives 0-3
    .word 1                          @ instruments
    .word 1 | ((snd_inst - snd_bank) << 8)  @ instrument 0: a wave (type 1)
snd_inst:
    .hword 0, 0                      @ wave 0 of archive 0
    .byte 60, 127, 127, 127, 127, 64 @ its key, attack, decay, sustain, release, pan
snd_seq:
    .byte 0x81, 0x00                 @ instrument 0
    .byte 0x3C, 0x7F, 0x30           @ key 60, velocity 127, 48 ticks
    .byte 0xFF                       @ end
    .p2align 2
