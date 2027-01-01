/* Divides for SH-3. GCC expects udivsi3 to change only r0, r1, r4 and T, and sdivsi3 r0 to r3 and T. */
    .text
    .little
    .macro  DIVIDE
    mov     #0, r1
    div0u
    .rept   32
    rotcl   r4
    div1    r5, r1
    .endr
    rotcl   r4
    .endm

    .align  2
    .globl  __udivsi3
__udivsi3:
    DIVIDE
    rts
    mov     r4, r0

    .align  2
    .globl  __sdivsi3
__sdivsi3:
    mov.l   r4, @-r15
    mov.l   r5, @-r15
    mov     r4, r2
    xor     r5, r2
    cmp/pz  r4
    bt      1f
    neg     r4, r4
1:  cmp/pz  r5
    bt      2f
    neg     r5, r5
2:  DIVIDE
    cmp/pz  r2
    bt      3f
    neg     r4, r4
3:  mov     r4, r0
    mov.l   @r15+, r5
    rts
    mov.l   @r15+, r4
