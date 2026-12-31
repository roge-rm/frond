@ FrondBench's fixed instruction loops for ARMv4 and up. See cpu.h for what each does.
@ FrondBench for Palm OS puts asm_code in a resource of its own, with a shorter run as a resource holds 64 KB at most.
#ifndef ASM_CODE_ADDS
#define ASM_CODE_ADDS 16384
#endif
    .text
    .arm

.macro FN name
    .align 5
    .globl \name
\name:
.endm

#ifndef ASM_ONLY_CODE
FN asm_add
    mov     r1, #0
    mov     r2, #1
1:  .rept   1024
    add     r1, r1, r2
    .endr
    subs    r0, r0, #1
    bne     1b
    mov     pc, lr

FN asm_logic
    mov     r1, #0
    mov     r2, #0x55
1:  .rept   256
    orr     r1, r1, r2
    eor     r1, r1, r2
    and     r1, r1, r2
    bic     r1, r1, r2
    .endr
    subs    r0, r0, #1
    bne     1b
    mov     pc, lr

FN asm_shift
    mov     r1, #1
    mov     r2, #1
1:  .rept   1024
    add     r1, r2, r1, lsl #3
    .endr
    subs    r0, r0, #1
    bne     1b
    mov     pc, lr

FN asm_mul
    mov     r3, #3
1:  .rept   512
    mul     r2, r3, r1
    mul     r3, r2, r1
    .endr
    subs    r0, r0, #1
    bne     1b
    mov     pc, lr

FN asm_mull
    stmfd   sp!, {r4, r5, lr}
    mov     r3, #3
1:  .rept   512
    umull   r4, r5, r3, r1
    umull   r3, r5, r4, r1
    .endr
    subs    r0, r0, #1
    bne     1b
    ldmfd   sp!, {r4, r5, pc}

FN asm_loop
1:  subs    r0, r0, #1
    bne     1b
    mov     pc, lr

FN asm_branch
1:  .rept   64
    b       . + 4
    .endr
    subs    r0, r0, #1
    bne     1b
    mov     pc, lr

FN asm_nottaken
1:  cmp     r0, #0
    .rept   256
    beq     2f
    .endr
    subs    r0, r0, #1
    bne     1b
2:  mov     pc, lr

FN asm_call
    str     lr, [sp, #-4]!
1:  .rept   64
    bl      3f
    .endr
    subs    r0, r0, #1
    bne     1b
    ldr     pc, [sp], #4
    .align  5
3:  mov     pc, lr

#endif

#ifndef ASM_NO_CODE
FN asm_code
    adr     ip, 4f
    ldr     r2, [ip]
    add     ip, ip, r2
    sub     ip, ip, r0
    mov     r2, #1
    mov     r3, #0
    mov     pc, ip
4:  .word   5f - 4b
    .align  5
    .rept   ASM_CODE_ADDS
    add     r3, r3, r2
    .endr
5:  subs    r1, r1, #1
    movne   pc, ip
    mov     pc, lr

#endif

#ifndef ASM_ONLY_CODE
@ Reads or writes 32 bytes a turn, one access at a time.
.macro ACCESS name, op, step, count
FN \name
1:  mov     ip, r0
    str     r1, [sp, #-4]!
2:
    .set    off, 0
    .rept   \count
    \op     r3, [ip, #off]
    .set    off, off + \step
    .endr
    add     ip, ip, #32
    subs    r1, r1, #32
    bne     2b
    ldr     r1, [sp], #4
    subs    r2, r2, #1
    bne     1b
    mov     pc, lr
.endm

    ACCESS  asm_read8, ldrb, 1, 32
    ACCESS  asm_read16, ldrh, 2, 16
    ACCESS  asm_read32, ldr, 4, 8
    ACCESS  asm_write8, strb, 1, 32
    ACCESS  asm_write16, strh, 2, 16
    ACCESS  asm_write32, str, 4, 8

.macro MULTI name, op
FN \name
    stmfd   sp!, {r4 - r11, lr}
1:  mov     ip, r0
    mov     lr, r1
2:  \op     ip!, {r4 - r11}
    subs    lr, lr, #32
    bne     2b
    subs    r2, r2, #1
    bne     1b
    ldmfd   sp!, {r4 - r11, pc}
.endm

    MULTI   asm_readm, ldmia
    MULTI   asm_writem, stmia

FN asm_copy32
    stmfd   sp!, {r4 - r7, lr}
1:  mov     r4, r0
    mov     r5, r1
    mov     r6, r2
2:  .rept   8
    ldr     r7, [r5], #4
    str     r7, [r4], #4
    .endr
    subs    r6, r6, #32
    bne     2b
    subs    r3, r3, #1
    bne     1b
    ldmfd   sp!, {r4 - r7, pc}

FN asm_copym
    stmfd   sp!, {r3 - r11, lr}
1:  str     r0, [sp, #-12]!
    str     r1, [sp, #4]
    str     r2, [sp, #8]
2:  ldmia   r1!, {r4 - r11}
    stmia   r0!, {r4 - r11}
    subs    r2, r2, #32
    bne     2b
    ldmia   sp!, {r0 - r2}
    subs    r3, r3, #1
    bne     1b
    ldmfd   sp!, {r3 - r11, pc}

.macro STRIDE name, op
FN \name
1:  mov     ip, r0
    str     r1, [sp, #-4]!
2:  .rept   8
    \op     r3, [ip], #32
    .endr
    subs    r1, r1, #256
    bne     2b
    ldr     r1, [sp], #4
    subs    r2, r2, #1
    bne     1b
    mov     pc, lr
.endm

    STRIDE  asm_readstride, ldr
    STRIDE  asm_writestride, str

FN asm_chase
1:  .rept   64
    ldr     r0, [r0]
    .endr
    subs    r1, r1, #1
    bne     1b
    mov     pc, lr
#endif
