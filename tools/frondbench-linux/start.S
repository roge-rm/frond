@ The program's first instructions, and the few system calls C can't make by itself.
    .text
    .arm
    .globl _start
_start:
    mov     fp, #0
    mov     r0, sp
    bic     sp, sp, #7
    bl      begin
1:  b       1b

@ The end of a signal handler: sigreturn.
    .globl signal_return
signal_return:
    swi     0x900077

@ long start_thread(void *stackTop, int (*code)(void *), void *context)
@ A thread that shares memory, files and signals. It ends when code returns.
    .globl start_thread
start_thread:
    stmfd   r0!, {r1, r2}
    mov     r1, r0
    ldr     r0, =0xf11              @ CLONE_VM, FS, FILES, SIGHAND and SIGCHLD
    swi     0x900078
    cmp     r0, #0
    movne   pc, lr
    ldmfd   sp!, {r1, r2}
    mov     r0, r2
    mov     lr, pc
    mov     pc, r1
    swi     0x900001
    .ltorg
    .section .note.GNU-stack, "", %progbits
