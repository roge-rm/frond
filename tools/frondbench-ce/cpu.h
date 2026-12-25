/*
 * The per-processor part. Each family has cpu-FAMILY.S with these functions, which do the same work on all of them:
 * one unit is one instruction, one access or one branch. A family without an instruction says so with a 0 below and
 * the test is reported as skipped.
 */
#ifndef FRONDBENCH_CPU_H
#define FRONDBENCH_CPU_H

#if defined(__arm__)
#define CPU_FAMILY "arm"
#define CPU_HAS_MULTI 1        /* loads and stores of eight registers */
#define CPU_HAS_LONG_MUL 1
#elif defined(__sh__)
#define CPU_FAMILY "sh3"
#define CPU_HAS_MULTI 0
#define CPU_HAS_LONG_MUL 1
#elif defined(__mips__)
#define CPU_FAMILY "mips"
#define CPU_HAS_MULTI 0
#define CPU_HAS_LONG_MUL 1
#else
#error No FrondBench processor file for this family
#endif

#define ASM_ADDS 1024          /* units in each loop of the fixed instruction runs: 4 KB, so it fits every cache */
#define ASM_NOTTAKEN 256
#define ASM_BRANCHES 64
#define ASM_CODE_BYTES 65536

/* Dependent adds, a mix of and/or/xor/clear, adds with a shifted operand. */
void asm_add(DWORD loops);
void asm_logic(DWORD loops);
void asm_shift(DWORD loops);
/* Dependent multiplies by b. Keep b small or large to see early finishes. */
void asm_mul(DWORD loops, DWORD b);
void asm_mull(DWORD loops, DWORD b);
/* The shortest loop, jumps to the next instruction, branches not taken, calls to an empty function. */
void asm_loop(DWORD loops);
void asm_branch(DWORD loops);
void asm_nottaken(DWORD loops);
void asm_call(DWORD loops);
/* Runs the last `bytes` of a 64 KB run of adds, `passes` times. */
void asm_code(DWORD bytes, DWORD passes);
/* One or more passes over a block; bytes is a multiple of 32, 256 for the strides. */
void asm_read8(void *p, DWORD bytes, DWORD passes);
void asm_read16(void *p, DWORD bytes, DWORD passes);
void asm_read32(void *p, DWORD bytes, DWORD passes);
void asm_readm(void *p, DWORD bytes, DWORD passes);
void asm_write8(void *p, DWORD bytes, DWORD passes);
void asm_write16(void *p, DWORD bytes, DWORD passes);
void asm_write32(void *p, DWORD bytes, DWORD passes);
void asm_writem(void *p, DWORD bytes, DWORD passes);
void asm_copy32(void *to, const void *from, DWORD bytes, DWORD passes);
void asm_copym(void *to, const void *from, DWORD bytes, DWORD passes);
/* One 32-bit access every 32 bytes. */
void asm_readstride(void *p, DWORD bytes, DWORD passes);
void asm_writestride(void *p, DWORD bytes, DWORD passes);
/* Follows a ring of pointers for loops * 64 loads. */
void asm_chase(void *start, DWORD loops);

#endif
