; The Frond guest channel for Microsoft's SH-3 tools (eVC++ 3, SHCL and SHASM), which don't take GCC's inline assembly.
;   SHASM.EXE -nologo -cpu=SH3 -Fofrond_sh3.obj frond_sh3.asm
; frond_channel.h declares both functions and builds its other calls on them.
;
; unsigned frond_probe(unsigned magic)
;   The channel's version, or 0 without one.
; unsigned frond_invoke(unsigned magic, unsigned call, const unsigned *args, frond_result *out)
;   args has four words. Returns the status, and writes the status and the low and high words of the value to out.
;   Without a channel that is FROND_NO_CHANNEL, 0, 0.
;
; 0x0f83 is PREF @R15, which changes nothing on a real SH-3 and puts the version in R0 when R0 held the magic number.
; 0xfacf is the call. It can't go in a delay slot, and is an illegal instruction without a channel.

    .export _frond_probe
    .export _frond_invoke
    .section .text, code, align=4

_frond_probe: .entry
    .prolog
    mov     R4,R0
    .data.w 0x0f83
    cmp/eq  R0,R4
    bf      have_version
    mov     #0,R0
have_version:
    rts
    nop
    .endf

_frond_invoke: .entry
    mov.l   R8,@-R15
    .prolog
    mov     R7,R8
    mov     R4,R0
    .data.w 0x0f83
    cmp/eq  R0,R4
    bt      no_channel
    mov     R4,R0
    mov     R5,R3
    mov     R6,R1
    mov.l   @(0,R1),R4
    mov.l   @(4,R1),R5
    mov.l   @(8,R1),R6
    mov.l   @(12,R1),R7
    .data.w 0xfacf
    bra     store
    nop
no_channel:
    mov     #0,R1
    mov     #0,R2
    mov     #8,R0
store:
    mov.l   R0,@(0,R8)
    mov.l   R1,@(4,R8)
    mov.l   R2,@(8,R8)
    rts
    mov.l   @R15+,R8
    .endf
    .end
