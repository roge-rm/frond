/* More fixed loops, for what an XScale does differently. See cpu-more.S. */
#ifndef FRONDBENCH_CPU_MORE_H
#define FRONDBENCH_CPU_MORE_H

#define MORE_OPS 512           /* units in each loop */
#define MORE_BRANCHES 32

void asm_mul_apart(DWORD loops, DWORD b);
void asm_mla(DWORD loops, DWORD b);
void asm_mul16(DWORD loops);
void asm_clz(DWORD loops);
void asm_loaduse(DWORD loops, void *p);
void asm_swap(DWORD loops, void *p);
void asm_branch_random(DWORD loops);
/* One or more passes over a block, bytes is a multiple of 32. p is on 8 bytes. */
void asm_read64(void *p, DWORD bytes, DWORD passes);
void asm_write64(void *p, DWORD bytes, DWORD passes);
void asm_copy_ahead(void *to, const void *from, DWORD bytes, DWORD passes);

#endif
