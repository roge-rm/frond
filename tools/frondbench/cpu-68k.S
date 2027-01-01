/* FrondBench's fixed 68000 instruction loops. detail.h says what each does. Every loop ends in the same two
   instructions as c_loop, so their time can be taken off. d0-d2 and a0-a1 are free to use, arguments are longs.
   They are in a code resource of their own, as one holds 32 KB. */
    .section cpu68k, "x"

    .macro  FN name
    .even
    .globl  \name
\name:
    .endm

    .macro  AGAIN
    subq.l  #1,%d0
    bne     1b
    rts
    .endm

    FN      c_loop
    move.l  4(%sp),%d0
1:  AGAIN

    FN      c_add
    move.l  4(%sp),%d0
    moveq   #0,%d1
    moveq   #1,%d2
1:  .rept   256
    add.l   %d2,%d1
    .endr
    AGAIN

    FN      c_add16
    move.l  4(%sp),%d0
    moveq   #0,%d1
    moveq   #1,%d2
1:  .rept   256
    add.w   %d2,%d1
    .endr
    AGAIN

    FN      c_nop
    move.l  4(%sp),%d0
1:  .rept   256
    nop
    .endr
    AGAIN

    FN      c_logic
    move.l  4(%sp),%d0
    moveq   #0,%d1
    moveq   #0x55,%d2
1:  .rept   64
    or.l    %d2,%d1
    eor.l   %d2,%d1
    and.l   %d2,%d1
    not.l   %d1
    .endr
    AGAIN

    FN      c_shift1
    move.l  4(%sp),%d0
    moveq   #1,%d1
1:  .rept   256
    lsl.l   #1,%d1
    .endr
    AGAIN

    FN      c_shift8
    move.l  4(%sp),%d0
    moveq   #1,%d1
1:  .rept   256
    lsl.l   #8,%d1
    .endr
    AGAIN

/* 63 places, 134 clocks for one word of code, so memory speed hardly counts. */
    FN      c_shift63
    move.l  4(%sp),%d0
    moveq   #1,%d1
    moveq   #63,%d2
1:  .rept   64
    lsl.l   %d2,%d1
    .endr
    AGAIN

    FN      c_mulu
    move.l  4(%sp),%d0
    move.l  8(%sp),%d2
    moveq   #3,%d1
1:  .rept   256
    mulu.w  %d2,%d1
    .endr
    AGAIN

    FN      c_muls
    move.l  4(%sp),%d0
    move.l  8(%sp),%d2
    moveq   #3,%d1
1:  .rept   256
    muls.w  %d2,%d1
    .endr
    AGAIN

/* 32 by 32 bits with a 32-bit answer, from three 16-bit multiplies as compilers do it. */
    FN      c_mul32
    move.l  4(%sp),%d0
    move.l  8(%sp),%d2
    movem.l %d3-%d5,-(%sp)
    move.l  %d2,%d5
    swap    %d5
    moveq   #3,%d1
1:  .rept   32
    move.l  %d1,%d3
    move.l  %d1,%d4
    swap    %d4
    mulu.w  %d5,%d3
    mulu.w  %d2,%d4
    add.w   %d3,%d4
    swap    %d4
    clr.w   %d4
    mulu.w  %d2,%d1
    add.l   %d4,%d1
    .endr
    subq.l  #1,%d0
    bne     1b
    movem.l (%sp)+,%d3-%d5
    rts

/* Each divide first loads its number again with a move.l. */
    FN      c_divu
    move.l  4(%sp),%d0
    movea.l #0x12345678,%a0
    move.l  #0x9abc,%d2
1:  .rept   128
    move.l  %a0,%d1
    divu.w  %d2,%d1
    .endr
    AGAIN

    FN      c_divs
    move.l  4(%sp),%d0
    movea.l #0x12345678,%a0
    move.l  #0x7abc,%d2
1:  .rept   128
    move.l  %a0,%d1
    divs.w  %d2,%d1
    .endr
    AGAIN

    FN      c_dbra
    move.l  4(%sp),%d0
1:  move.w  #255,%d1
2:  dbra    %d1,2b
    AGAIN

/* bra.w to the next instruction. */
    FN      c_branch
    move.l  4(%sp),%d0
1:  .rept   64
    .word   0x6000,0x0002
    .endr
    AGAIN

/* beq.s, never taken as d1 is 1. */
    FN      c_nottaken
    move.l  4(%sp),%d0
1:  moveq   #1,%d1
    .rept   256
    .word   0x6702
    .endr
    AGAIN

    FN      c_call
    move.l  4(%sp),%d0
1:  .rept   64
    bsr.w   c_empty
    .endr
    AGAIN

/* Calls through an address, or to c_empty when it's 0. */
    FN      c_callptr
    move.l  4(%sp),%d0
    move.l  8(%sp),%d1
    movea.l %d1,%a0
    bne     1f
    lea     c_empty(%pc),%a0
1:  .rept   64
    jsr     (%a0)
    .endr
    AGAIN

    FN      c_empty
    rts

/* Passes over a block of memory, 128 bytes a turn. */
    .macro  PASS name
    FN      \name
    move.l  12(%sp),%d0
    move.l  %d3,-(%sp)
    move.l  #128,%d3
1:  movea.l 8(%sp),%a0
    move.l  12(%sp),%d2
2:
    .endm

    .macro  ENDPASS
    sub.l   %d3,%d2
    bne     2b
    subq.l  #1,%d0
    bne     1b
    move.l  (%sp)+,%d3
    rts
    .endm

    PASS    c_read8
    .rept   128
    move.b  (%a0)+,%d1
    .endr
    ENDPASS

    PASS    c_read16
    .rept   64
    move.w  (%a0)+,%d1
    .endr
    ENDPASS

    PASS    c_read32
    .rept   32
    move.l  (%a0)+,%d1
    .endr
    ENDPASS

    PASS    c_write8
    .rept   128
    move.b  %d1,(%a0)+
    .endr
    ENDPASS

    PASS    c_write16
    .rept   64
    move.w  %d1,(%a0)+
    .endr
    ENDPASS

    PASS    c_write32
    .rept   32
    move.l  %d1,(%a0)+
    .endr
    ENDPASS

/* Eight registers at a time. */
    FN      c_readm
    movem.l %d3-%d7/%a2-%a6,-(%sp)
    move.l  52(%sp),%d0
    movea.l #128,%a4
1:  movea.l 44(%sp),%a0
    move.l  48(%sp),%d2
2:  .rept   4
    movem.l (%a0)+,%d1/%d3-%d7/%a2-%a3
    .endr
    sub.l   %a4,%d2
    bne     2b
    subq.l  #1,%d0
    bne     1b
    movem.l (%sp)+,%d3-%d7/%a2-%a6
    rts

    FN      c_writem
    movem.l %d3-%d7/%a2-%a6,-(%sp)
    move.l  52(%sp),%d0
    movea.l #128,%a4
1:  movea.l 44(%sp),%a0
    move.l  48(%sp),%d2
2:  movem.l %d1/%d3-%d7/%a2-%a3,(%a0)
    movem.l %d1/%d3-%d7/%a2-%a3,32(%a0)
    movem.l %d1/%d3-%d7/%a2-%a3,64(%a0)
    movem.l %d1/%d3-%d7/%a2-%a3,96(%a0)
    lea     128(%a0),%a0
    sub.l   %a4,%d2
    bne     2b
    subq.l  #1,%d0
    bne     1b
    movem.l (%sp)+,%d3-%d7/%a2-%a6
    rts

/* c_copy(to, from, bytes, passes) */
    .macro  COPY name, op, count
    FN      \name
    move.l  16(%sp),%d0
    move.l  %d3,-(%sp)
    move.l  #128,%d3
1:  movea.l 8(%sp),%a0
    movea.l 12(%sp),%a1
    move.l  16(%sp),%d2
2:  .rept   \count
    \op     (%a1)+,(%a0)+
    .endr
    ENDPASS
    .endm

    COPY    c_copy8, move.b, 128
    COPY    c_copy16, move.w, 64
    COPY    c_copy32, move.l, 32

/* Follows a ring of pointers for loops * 64 loads. */
    FN      c_chase
    move.l  4(%sp),%d0
    movea.l 8(%sp),%a0
1:  .rept   64
    movea.l (%a0),%a0
    .endr
    AGAIN
