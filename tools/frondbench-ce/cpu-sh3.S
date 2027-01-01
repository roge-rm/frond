/* FrondBench's fixed instruction loops for SH-3. See cpu.h for what each does. */
    .text
    .little

.macro FN name
    .align 5
    .globl \name
\name:
.endm

/* Back to 1 for another turn when it is further away than bf reaches. */
.macro AGAIN reg
    dt      \reg
    bt      9f
    bra     1b
    nop
9:
.endm

FN asm_add
    mov     #0, r1
    mov     #1, r2
1:  .rept   1024
    add     r2, r1
    .endr
    AGAIN   r4
    rts
    nop

FN asm_logic
    mov     #0, r1
    mov     #0x55, r2
1:  .rept   256
    or      r2, r1
    xor     r2, r1
    and     r2, r1
    not     r1, r1
    .endr
    AGAIN   r4
    rts
    nop

/* Shift and add in turn. */
FN asm_shift
    mov     #1, r1
    mov     #1, r2
1:  .rept   512
    shll2   r1
    add     r2, r1
    .endr
    AGAIN   r4
    rts
    nop

/* 256 multiplies a turn and four times the turns. */
FN asm_mul
    shll2   r4
    mov     #3, r1
1:  .rept   256
    mul.l   r5, r1
    sts     macl, r1
    .endr
    AGAIN   r4
    rts
    nop

FN asm_mull
    shll2   r4
    mov     #3, r1
1:  .rept   256
    dmulu.l r5, r1
    sts     macl, r1
    sts     mach, r2
    .endr
    AGAIN   r4
    rts
    nop

FN asm_loop
1:  dt      r4
    bf      1b
    rts
    nop

FN asm_branch
1:  .rept   64
    bra     . + 4
    nop
    .endr
    AGAIN   r4
    rts
    nop

FN asm_nottaken
1:  tst     r4, r4
    .rept   256
    bt      . + 4
    .endr
    AGAIN   r4
    rts
    nop

FN asm_call
    sts.l   pr, @-r15
1:  .rept   64
    bsr     3f
    nop
    .endr
    AGAIN   r4
    lds.l   @r15+, pr
    rts
    nop
    .align  5
3:  rts
    nop

FN asm_code
    mov.l   4f, r0
    sub     r4, r0
    mov     #1, r2
    mov     #0, r3
    jmp     @r0
    nop
    .align  2
4:  .long   5f
    .align  5
    .rept   32768
    add     r2, r3
    .endr
5:  dt      r5
    bt      6f
    jmp     @r0
    nop
6:  rts
    nop

/* r1 walks the block and r2 counts its 32-byte turns. */
.macro BLOCK name
FN \name
1:  mov     r4, r1
    mov     r5, r2
    shlr2   r2
    shlr2   r2
    shlr    r2
2:
.endm

.macro BLOCK_END
    dt      r2
    bf      2b
    dt      r6
    bf      1b
    rts
    nop
.endm

.macro READ name, op, count
    BLOCK   \name
    .rept   \count
    \op     @r1+, r0
    .endr
    BLOCK_END
.endm

    READ    asm_read8, mov.b, 32
    READ    asm_read16, mov.w, 16
    READ    asm_read32, mov.l, 8

    BLOCK   asm_write8
    .rept   2
    .irp    off, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
    mov.b   r0, @(\off, r1)
    .endr
    add     #16, r1
    .endr
    BLOCK_END

    BLOCK   asm_write16
    .irp    off, 0,2,4,6,8,10,12,14,16,18,20,22,24,26,28,30
    mov.w   r0, @(\off, r1)
    .endr
    add     #32, r1
    BLOCK_END

    BLOCK   asm_write32
    .irp    off, 0,4,8,12,16,20,24,28
    mov.l   r0, @(\off, r1)
    .endr
    add     #32, r1
    BLOCK_END

FN asm_copy32
1:  mov     r4, r1
    mov     r5, r2
    mov     r6, r3
    shlr2   r3
    shlr2   r3
    shlr    r3
2:  .irp    off, 0,4,8,12,16,20,24,28
    mov.l   @r2+, r0
    mov.l   r0, @(\off, r1)
    .endr
    add     #32, r1
    dt      r3
    bf      2b
    dt      r7
    bf      1b
    rts
    nop

FN asm_readstride
1:  mov     r4, r1
    mov     r5, r2
    shlr8   r2
2:  .rept   8
    mov.l   @r1, r0
    add     #32, r1
    .endr
    BLOCK_END

FN asm_writestride
1:  mov     r4, r1
    mov     r5, r2
    shlr8   r2
2:  .rept   8
    mov.l   r0, @r1
    add     #32, r1
    .endr
    BLOCK_END

FN asm_chase
1:  .rept   64
    mov.l   @r4, r4
    .endr
    dt      r5
    bf      1b
    rts
    nop
