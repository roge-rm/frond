/* FrondBench's fixed instruction loops for MIPS III. See cpu.h for what each does. */
    .set    noreorder
    .set    noat
    .set    nomacro
    .text

.macro FN name
    .balign 32
    .globl  \name
\name:
.endm

.macro AGAIN reg
    addiu   \reg, \reg, -1
    bnez    \reg, 1b
    nop
.endm

.macro DONE
    jr      $31
    nop
.endm

FN asm_add
    move    $2, $0
    li      $3, 1
1:  .rept   1024
    addu    $2, $2, $3
    .endr
    AGAIN   $4
    DONE

FN asm_logic
    move    $2, $0
    li      $3, 0x55
1:  .rept   256
    or      $2, $2, $3
    xor     $2, $2, $3
    and     $2, $2, $3
    nor     $2, $2, $0
    .endr
    AGAIN   $4
    DONE

# Shift and add in turn.
FN asm_shift
    li      $2, 1
    li      $3, 1
1:  .rept   512
    sll     $2, $2, 2
    addu    $2, $2, $3
    .endr
    AGAIN   $4
    DONE

# 256 multiplies a turn and four times the turns. MIPS III needs two instructions between MFLO or MFHI and a multiply.
FN asm_mul
    sll     $4, $4, 2
    li      $2, 3
1:  .rept   256
    multu   $2, $5
    mflo    $2
    nop
    nop
    .endr
    AGAIN   $4
    DONE

FN asm_mull
    sll     $4, $4, 2
    li      $2, 3
1:  .rept   256
    multu   $2, $5
    mflo    $2
    mfhi    $3
    nop
    nop
    .endr
    AGAIN   $4
    DONE

FN asm_loop
    addiu   $4, $4, -1
1:  bnez    $4, 1b
    addiu   $4, $4, -1
    DONE

FN asm_branch
1:  .rept   64
    b       . + 8
    nop
    .endr
    AGAIN   $4
    DONE

FN asm_nottaken
1:  .rept   256
    beqz    $4, 2f
    nop
    .endr
    AGAIN   $4
2:  DONE

FN asm_call
    move    $8, $31
1:  .rept   64
    jal     3f
    nop
    .endr
    AGAIN   $4
    jr      $8
    nop
    .balign 32
3:  DONE

FN asm_code
    lui     $8, %hi(5f)
    addiu   $8, $8, %lo(5f)
    subu    $8, $8, $4
    li      $3, 1
    move    $2, $0
    jr      $8
    nop
    .balign 32
    .rept   16384
    addu    $2, $2, $3
    .endr
5:  addiu   $5, $5, -1
    beqz    $5, 6f
    nop
    jr      $8
    nop
6:  DONE

# $8 walks the block and $9 is its end.
.macro BLOCK name
FN \name
1:  move    $8, $4
    addu    $9, $4, $5
2:
.endm

.macro BLOCK_END step
    addiu   $8, $8, \step
    bne     $8, $9, 2b
    nop
    AGAIN   $6
    DONE
.endm

.macro ACCESS name, op, step, count
    BLOCK   \name
    .set    off, 0
    .rept   \count
    \op     $3, off($8)
    .set    off, off + \step
    .endr
    BLOCK_END 32
.endm

    ACCESS  asm_read8, lbu, 1, 32
    ACCESS  asm_read16, lhu, 2, 16
    ACCESS  asm_read32, lw, 4, 8
    ACCESS  asm_write8, sb, 1, 32
    ACCESS  asm_write16, sh, 2, 16
    ACCESS  asm_write32, sw, 4, 8

.macro STRIDE name, op
    BLOCK   \name
    .set    off, 0
    .rept   8
    \op     $3, off($8)
    .set    off, off + 32
    .endr
    BLOCK_END 256
.endm

    STRIDE  asm_readstride, lw
    STRIDE  asm_writestride, sw

FN asm_copy32
1:  move    $8, $4
    move    $10, $5
    addu    $9, $4, $6
2:  .set    off, 0
    .rept   8
    lw      $3, off($10)
    sw      $3, off($8)
    .set    off, off + 4
    .endr
    addiu   $10, $10, 32
    addiu   $8, $8, 32
    bne     $8, $9, 2b
    nop
    AGAIN   $7
    DONE

FN asm_chase
1:  .rept   64
    lw      $4, 0($4)
    .endr
    AGAIN   $5
    DONE
