@ Loops for ARMv5TE beside those in ../frondbench-ce/cpu-arm.S.
    .arch armv5te
    .text
    .arm

.macro FN name
    .align 5
    .globl \name
\name:
.endm

@ Multiplies that don't wait for each other's result.
FN asm_mul_apart
    stmfd   sp!, {r4, r5, lr}
    mov     r3, #3
1:  .rept   128
    mul     r2, r3, r1
    mul     r4, r3, r1
    mul     r5, r3, r1
    mul     ip, r3, r1
    .endr
    subs    r0, r0, #1
    bne     1b
    ldmfd   sp!, {r4, r5, pc}

FN asm_mla
    mov     r2, #3
    mov     r3, #0
1:  .rept   512
    mla     r3, r2, r1, r3
    .endr
    subs    r0, r0, #1
    bne     1b
    mov     pc, lr

FN asm_mul16
    mov     r1, #3
    mov     r2, #5
1:  .rept   512
    smulbb  r1, r2, r1
    .endr
    subs    r0, r0, #1
    bne     1b
    mov     pc, lr

FN asm_clz
    mov     r1, #3
1:  .rept   512
    clz     r1, r1
    .endr
    subs    r0, r0, #1
    bne     1b
    mov     pc, lr

@ A load and an add that needs it at once, 512 pairs.
FN asm_loaduse
    mov     r3, #0
1:  .rept   512
    ldr     r2, [r1]
    add     r3, r3, r2
    .endr
    subs    r0, r0, #1
    bne     1b
    mov     pc, lr

FN asm_swap
    mov     r2, #1
1:  .rept   512
    swp     r2, r2, [r1]
    .endr
    subs    r0, r0, #1
    bne     1b
    mov     pc, lr

@ 32 branches a loop, each taken by one bit of a number that changes every time.
FN asm_branch_random
    ldr     r1, =0x12345678
1:  eor     r1, r1, r1, lsl #13
    eor     r1, r1, r1, lsr #17
    eor     r1, r1, r1, lsl #5
    .set    bit, 0
    .rept   32
    tst     r1, #(1 << bit)
    beq     . + 8
    mov     r2, r1
    .set    bit, bit + 1
    .endr
    subs    r0, r0, #1
    bne     1b
    mov     pc, lr
    .ltorg

.macro DOUBLES name, op
FN \name
    stmfd   sp!, {r4, r5, lr}
1:  mov     ip, r0
    mov     lr, r1
2:  \op     r4, [ip], #8
    \op     r4, [ip], #8
    \op     r4, [ip], #8
    \op     r4, [ip], #8
    subs    lr, lr, #32
    bne     2b
    subs    r2, r2, #1
    bne     1b
    ldmfd   sp!, {r4, r5, pc}
.endm

    DOUBLES asm_read64, ldrd
    DOUBLES asm_write64, strd

@ The copy an XScale library uses: doubles, with the next lines asked for early.
FN asm_copy_ahead
    stmfd   sp!, {r4 - r7, lr}
1:  mov     r4, r0
    mov     r5, r1
    mov     ip, r2
2:  pld     [r5, #96]
    .rept   4
    ldrd    r6, [r5], #8
    strd    r6, [r4], #8
    .endr
    subs    ip, ip, #32
    bne     2b
    subs    r3, r3, #1
    bne     1b
    ldmfd   sp!, {r4 - r7, pc}
    .section .note.GNU-stack, "", %progbits
