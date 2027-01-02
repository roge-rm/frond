/*
 * The Frond guest channel, for programs that run inside Frond. It needs no library and no headers.
 *
 * Start Frond with --guest-channel. Without it, and on a real machine, every call here returns FROND_NO_CHANNEL and
 * does nothing else, so a program can keep them in.
 *
 * One instruction does every call. ARM is further down. On SH-3 it is the word 0xfacf, with
 *   r0 = FROND_MAGIC, r3 = call number, r4 to r7 = arguments
 * and it returns r0 = status, r1 and r2 = the low and high words of the value. Nothing else changes. It costs one
 * cycle and its fetch, whatever the call does. It can't go in a delay slot.
 *
 * With no channel that word is an illegal instruction, and Windows CE ends the program. So each call asks first, with
 * PREF @r15 and FROND_MAGIC in r0. A real SH-3 only prefetches the top of the stack, which changes no register and
 * can't fault. With a channel r0 comes back as the channel's version. Code that uses the word by itself has to ask too.
 *
 * On ARM the call is UDF #0xfacf (0xe7ffacff), or UDF #0xcf (0xdecf) in Thumb code, with
 *   r0 = FROND_MAGIC, r1 = call number, r2 to r5 = arguments
 * and the same results in r0 to r2. The question is ORR r0, r0, r0 (0xe1800000), or MOV r12, r12 (0x46e4) in Thumb,
 * which do nothing on any ARM. It works on the PXA25x, PXA27x and PXA310 machines in Exact so far.
 *
 * GCC needs only this file. Other compilers for SH-3 get the same functions from frond_sh3.asm beside it, which SHASM assembles.
 * The calls that take a name or text read it from your memory: see frond_text_call.
 *
 * Copyright (c) 2027 Frond contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
 * documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
 * rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
 * WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
 * COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */
#ifndef FROND_CHANNEL_H
#define FROND_CHANNEL_H

#define FROND_CHANNEL_VERSION 1
#define FROND_MAGIC 0x444e5246u
#define FROND_MAX_TEXT 1024 /* bytes in a log call */
#define FROND_MAX_NAME 63   /* bytes in a label or range name */

enum frond_call_number {
    FROND_VERSION = 0,
    FROND_CYCLES = 1,            /* emulated CPU cycles since Frond started the machine */
    FROND_MILLISECONDS = 2,      /* the same in emulated milliseconds */
    FROND_MARKER = 3,            /* id, value */
    FROND_LOG = 4,               /* text, length */
    FROND_PROFILE_START = 5,     /* mode, interval in cycles, label, label length */
    FROND_PROFILE_STOP = 6,
    FROND_PROFILE_LAP = 7,       /* label, label length: ends the window and starts another */
    FROND_RANGE_ADD = 8,         /* start, length, tag, generation: retires what it overlaps */
    FROND_RANGE_RETIRE = 9,      /* tag, generation */
    FROND_RANGE_RETIRE_SPAN = 10, /* start, length: every range it touches */
    FROND_RANGE_NAME = 11,       /* start, length, name, name length */
    /* For a helper that starts programs for the host (tools/guest-channel/FrondJobs.c). The value of hello, next,
       started and poll is a word and the milliseconds until the helper's next call. */
    FROND_JOB_HELLO = 12,        /* helper version */
    FROND_JOB_NEXT = 13,         /* gives a job number, or 0 */
    FROND_JOB_TEXT = 14,         /* job, field, offset: gives 8 bytes of UTF-8, zeros past the end */
    FROND_JOB_STARTED = 15,      /* job, process ID, its slot or 0xffffffff: gives an order */
    FROND_JOB_POLL = 16,         /* job: gives an order */
    FROND_JOB_DONE = 17,         /* job, outcome, exit or error code */
    /* A named file of results, kept by Frond for the host. */
    FROND_RESULT_BEGIN = 18,     /* name, name length: gives its number */
    FROND_RESULT_DATA = 19,      /* number, data, length up to FROND_MAX_TEXT: adds to it */
    FROND_RESULT_END = 20        /* number: it is whole */
};

enum frond_status {
    FROND_OK = 0,
    FROND_UNKNOWN_CALL = 1,
    FROND_BAD_ARGUMENT = 2,
    FROND_BAD_POINTER = 3,
    FROND_NOT_PRESENT = 4, /* value is an address with no translation loaded: read it and call again */
    FROND_BUSY = 5,
    FROND_LIMIT = 6,
    FROND_NOT_RUNNING = 7,
    FROND_NO_CHANNEL = 8 /* from this header: a real machine, or Frond without --guest-channel */
};

enum frond_profile_mode {
    FROND_EVERY = 0,   /* every instruction, a row a PC */
    FROND_RANGES = 1,  /* the same, with PCs outside the ranges in one row */
    FROND_SAMPLED = 2  /* the PC every interval cycles */
};

enum frond_job {
    FROND_HELPER_VERSION = 1,
    FROND_JOB_PROGRAM = 0, FROND_JOB_ARGUMENTS = 1,     /* fields */
    FROND_JOB_CARRY_ON = 0, FROND_JOB_END = 1,          /* orders */
    FROND_JOB_EXITED = 0, FROND_JOB_NOT_STARTED = 1,    /* outcomes */
    FROND_JOB_ENDED = 2, FROND_JOB_STILL_RUNNING = 3    /* at Frond's order */
};

typedef struct {
    unsigned int status;
    unsigned int low, high;
} frond_result;

/* In frond_sh3.asm, for compilers without GCC's inline assembly. */
#ifdef __cplusplus
extern "C" {
#endif
extern unsigned int frond_probe(unsigned int magic);
extern unsigned int frond_invoke(unsigned int magic, unsigned int call, const unsigned int *args, frond_result *out);
#ifdef __cplusplus
}
#endif

#ifndef FROND_CONSTANTS_ONLY

#if defined(__GNUC__)
typedef unsigned long long frond_uint64;
#define FROND_INLINE static __inline__
#else
typedef unsigned __int64 frond_uint64;
#define FROND_INLINE static __inline
#endif

#if defined(__GNUC__) && defined(__sh__)
/* The channel's version, or 0 when there is none. Safe on any SH-3. */
FROND_INLINE unsigned int frond_version(void) {
    register unsigned int r0 __asm__("r0") = FROND_MAGIC;
    __asm__ __volatile__("pref @r15" : "+r"(r0));
    return r0 == FROND_MAGIC ? 0 : r0;
}

FROND_INLINE frond_result frond_call(unsigned int call, unsigned int a, unsigned int b, unsigned int c,
                                          unsigned int d) {
    frond_result result = {FROND_NO_CHANNEL, 0, 0};
    if (!frond_version()) return result;
    {
        register unsigned int r0 __asm__("r0") = FROND_MAGIC;
        register unsigned int r1 __asm__("r1");
        register unsigned int r2 __asm__("r2");
        register unsigned int r3 __asm__("r3") = call;
        register unsigned int r4 __asm__("r4") = a;
        register unsigned int r5 __asm__("r5") = b;
        register unsigned int r6 __asm__("r6") = c;
        register unsigned int r7 __asm__("r7") = d;
        __asm__ __volatile__(".word 0xfacf"
                             : "+r"(r0), "=r"(r1), "=r"(r2)
                             : "r"(r3), "r"(r4), "r"(r5), "r"(r6), "r"(r7)
                             : "memory");
        result.status = r0;
        result.low = r1;
        result.high = r2;
    }
    return result;
}
#elif defined(__GNUC__) && defined(__arm__)
#if defined(__thumb__)
#define FROND_ASK ".short 0x46e4"
#define FROND_CALL ".short 0xdecf"
#else
#define FROND_ASK ".long 0xe1800000"
#define FROND_CALL ".long 0xe7ffacff"
#endif
/* The channel's version, or 0 when there is none. Safe on any ARM. */
FROND_INLINE unsigned int frond_version(void) {
    register unsigned int r0 __asm__("r0") = FROND_MAGIC;
    __asm__ __volatile__(FROND_ASK : "+r"(r0));
    return r0 == FROND_MAGIC ? 0 : r0;
}

FROND_INLINE frond_result frond_call(unsigned int call, unsigned int a, unsigned int b, unsigned int c,
                                     unsigned int d) {
    frond_result result = {FROND_NO_CHANNEL, 0, 0};
    if (!frond_version()) return result;
    {
        register unsigned int r0 __asm__("r0") = FROND_MAGIC;
        register unsigned int r1 __asm__("r1") = call;
        register unsigned int r2 __asm__("r2") = a;
        register unsigned int r3 __asm__("r3") = b;
        register unsigned int r4 __asm__("r4") = c;
        register unsigned int r5 __asm__("r5") = d;
        __asm__ __volatile__(FROND_CALL : "+r"(r0), "+r"(r1), "+r"(r2) : "r"(r3), "r"(r4), "r"(r5) : "memory");
        result.status = r0;
        result.low = r1;
        result.high = r2;
    }
    return result;
}
#elif defined(SHx) || defined(_SH3_) || defined(__sh__)
FROND_INLINE unsigned int frond_version(void) { return frond_probe(FROND_MAGIC); }

FROND_INLINE frond_result frond_call(unsigned int call, unsigned int a, unsigned int b, unsigned int c,
                                     unsigned int d) {
    unsigned int args[4];
    frond_result result;
    args[0] = a;
    args[1] = b;
    args[2] = c;
    args[3] = d;
    frond_invoke(FROND_MAGIC, call, args, &result);
    return result;
}
#else
#error "The Frond guest channel has no instruction for this processor yet"
#endif

/* Reads the missing byte so the system loads its page. This faults on a bad pointer, as any other read of it does.
   Define your own to check the pointer first. */
#ifndef FROND_TOUCH
#define FROND_TOUCH(address) ((void)*(volatile const unsigned char *)(address))
#endif

FROND_INLINE frond_result frond_text_call(unsigned int call, unsigned int a, unsigned int b, unsigned int c,
                                               unsigned int d) {
    int tries = 8;
    for (;;) {
        frond_result result = frond_call(call, a, b, c, d);
        if (result.status != FROND_NOT_PRESENT || !tries--) return result;
        FROND_TOUCH(result.low);
    }
}

FROND_INLINE unsigned int frond_marker(unsigned int id, unsigned int value) {
    return frond_call(FROND_MARKER, id, value, 0, 0).status;
}

FROND_INLINE frond_uint64 frond_cycles(void) {
    frond_result result = frond_call(FROND_CYCLES, 0, 0, 0, 0);
    return (frond_uint64)result.high << 32 | result.low;
}

FROND_INLINE unsigned int frond_log(const char *text, unsigned int length) {
    return frond_text_call(FROND_LOG, (unsigned int)text, length, 0, 0).status;
}

FROND_INLINE unsigned int frond_profile_start(unsigned int mode, unsigned int interval, const char *label,
                                                   unsigned int length) {
    return frond_text_call(FROND_PROFILE_START, mode, interval, (unsigned int)label, length).status;
}

FROND_INLINE unsigned int frond_profile_stop(void) { return frond_call(FROND_PROFILE_STOP, 0, 0, 0, 0).status; }

FROND_INLINE unsigned int frond_profile_lap(const char *label, unsigned int length) {
    return frond_text_call(FROND_PROFILE_LAP, (unsigned int)label, length, 0, 0).status;
}

FROND_INLINE unsigned int frond_range_add(const void *start, unsigned int length, unsigned int tag,
                                               unsigned int generation) {
    return frond_call(FROND_RANGE_ADD, (unsigned int)start, length, tag, generation).status;
}

FROND_INLINE unsigned int frond_range_retire(unsigned int tag, unsigned int generation) {
    return frond_call(FROND_RANGE_RETIRE, tag, generation, 0, 0).status;
}

/* Adds up to FROND_MAX_TEXT bytes to the result with this number. */
FROND_INLINE frond_result frond_result_part(unsigned int number, const void *data, unsigned int length) {
    int tries = 8;
    for (;;) {
        frond_result result = frond_call(FROND_RESULT_DATA, number, (unsigned int)data, length, 0);
        if (result.status != FROND_NOT_PRESENT || !tries--) return result;
        FROND_TOUCH(result.low);
    }
}

/* Sends a whole result under a name of visible characters, with no spaces, quotes or backslashes. */
FROND_INLINE unsigned int frond_send_result(const char *name, unsigned int name_length, const void *data,
                                            unsigned int length) {
    const char *from = (const char *)data;
    frond_result result = frond_text_call(FROND_RESULT_BEGIN, (unsigned int)name, name_length, 0, 0);
    unsigned int number = result.low;
    while (result.status == FROND_OK && length) {
        unsigned int part = length < FROND_MAX_TEXT ? length : FROND_MAX_TEXT;
        result = frond_result_part(number, from, part);
        from += part;
        length -= part;
    }
    return result.status == FROND_OK ? frond_call(FROND_RESULT_END, number, 0, 0, 0).status : result.status;
}

#endif /* FROND_CONSTANTS_ONLY */

#endif
