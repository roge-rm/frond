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
#define CPU_HAS_DIRECT 1       /* a safe way to the screen's memory */
#define CPU_OP_BYTES 4
#elif defined(__sh__)
#define CPU_FAMILY "sh3"
#define CPU_HAS_MULTI 0
#define CPU_HAS_LONG_MUL 1
#define CPU_HAS_DIRECT 0       /* also, GXGetDisplayProperties returns a structure another way than GCC */
#define CPU_OP_BYTES 2
#elif defined(__mips__)
#define CPU_FAMILY "mips"
#define CPU_HAS_MULTI 0
#define CPU_HAS_LONG_MUL 1
#define CPU_HAS_DIRECT 0
#define CPU_OP_BYTES 4
#else
#error No FrondBench processor file for this family
#endif

#define ASM_ADDS 1024          /* units in each loop of the fixed instruction runs: 4 KB, so it fits every cache */
#define ASM_NOTTAKEN 256
#define ASM_BRANCHES 64
#define ASM_CODE_BYTES 65536

/*
 * Test versions, where a family can't do the work of version 1. Shift: shift and add in turn. Mul and mull: reading the
 * result is its own instruction, with two empty ones after it on MIPS. Branches and calls: with an empty delay slot.
 * Code: two bytes an add on SH-3. Div and soft: the routines in runtime.c and runtime-sh3.S.
 */
#if defined(__sh__)
#define VERSION_LOGIC 2        /* or, xor, and, not */
#define VERSION_SHIFT 2
#define VERSION_MUL 3
#define VERSION_BRANCH 2
#define VERSION_NOTTAKEN 1
#define VERSION_CODE 2
#define VERSION_DIV 2
#define VERSION_SOFT 2
#elif defined(__mips__)
#define VERSION_LOGIC 2
#define VERSION_SHIFT 2
#define VERSION_MUL 2
#define VERSION_BRANCH 2
#define VERSION_NOTTAKEN 2
#define VERSION_CODE 1
#define VERSION_DIV 1
#define VERSION_SOFT 2
#else
#define VERSION_LOGIC 1
#define VERSION_SHIFT 1
#define VERSION_MUL 1
#define VERSION_BRANCH 1
#define VERSION_NOTTAKEN 1
#define VERSION_CODE 1
#define VERSION_DIV 1
#define VERSION_SOFT 1
#endif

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
