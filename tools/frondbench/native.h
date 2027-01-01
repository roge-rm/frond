/* What the 68k side asks of the ARM part. It passes six big-endian longs: op, loops, block, from, bytes, value. */
enum {
    N_NOTHING, N_ADD, N_LOGIC, N_SHIFT, N_MUL, N_MULL, N_LOOP, N_BRANCH, N_NOTTAKEN, N_CALL,
    N_CODE,                      /* block is the asm_code resource */
    N_READ8, N_READ16, N_READ32, N_READM, N_READSTRIDE,
    N_CHASE, N_RING,             /* N_RING makes one, loops cells, value bytes apart */
    N_WRITE8, N_WRITE16, N_WRITE32, N_WRITEM, N_WRITESTRIDE, N_COPY32, N_COPYM   /* value 1 reads small blocks first */
};
