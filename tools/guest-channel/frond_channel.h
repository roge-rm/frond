/*
 * The Frond guest channel, for programs that run inside Frond. It needs no library and no headers.
 *
 * Start Frond with --guest-channel. Without it, and on a real machine, every call here returns FROND_NO_CHANNEL and
 * does nothing else, so a program can keep them in.
 *
 * One instruction does every call. On SH-3 it is the word 0xfacf, with
 *   r0 = FROND_MAGIC, r3 = call number, r4 to r7 = arguments
 * and it returns r0 = status, r1 and r2 = the low and high words of the value. Nothing else changes. It costs one
 * cycle and its fetch, whatever the call does. It can't go in a delay slot.
 *
 * With no channel that word is an illegal instruction, and Windows CE ends the program. So each call asks first, with
 * PREF @r15 and FROND_MAGIC in r0. A real SH-3 only prefetches the top of the stack, which changes no register and
 * can't fault. With a channel r0 comes back as the channel's version. Code that uses the word by itself has to ask too.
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
    FROND_RANGE_NAME = 11        /* start, length, name, name length */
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

typedef struct {
    unsigned int status;
    unsigned int low, high;
} frond_result;

#ifndef FROND_CONSTANTS_ONLY

#if defined(__GNUC__) && defined(__sh__)
/* The channel's version, or 0 when there is none. Safe on any SH-3. */
static __inline__ unsigned int frond_version(void) {
    register unsigned int r0 __asm__("r0") = FROND_MAGIC;
    __asm__ __volatile__("pref @r15" : "+r"(r0));
    return r0 == FROND_MAGIC ? 0 : r0;
}

static __inline__ frond_result frond_call(unsigned int call, unsigned int a, unsigned int b, unsigned int c,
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
#else
#error "The Frond guest channel has no instruction for this processor yet"
#endif

/* Reads the missing byte so the system loads its page. This faults on a bad pointer, as any other read of it does.
   Define your own to check the pointer first. */
#ifndef FROND_TOUCH
#define FROND_TOUCH(address) ((void)*(volatile const unsigned char *)(address))
#endif

static __inline__ frond_result frond_text_call(unsigned int call, unsigned int a, unsigned int b, unsigned int c,
                                               unsigned int d) {
    int tries = 8;
    for (;;) {
        frond_result result = frond_call(call, a, b, c, d);
        if (result.status != FROND_NOT_PRESENT || !tries--) return result;
        FROND_TOUCH(result.low);
    }
}

static __inline__ unsigned int frond_marker(unsigned int id, unsigned int value) {
    return frond_call(FROND_MARKER, id, value, 0, 0).status;
}

static __inline__ unsigned long long frond_cycles(void) {
    frond_result result = frond_call(FROND_CYCLES, 0, 0, 0, 0);
    return (unsigned long long)result.high << 32 | result.low;
}

static __inline__ unsigned int frond_log(const char *text, unsigned int length) {
    return frond_text_call(FROND_LOG, (unsigned int)text, length, 0, 0).status;
}

static __inline__ unsigned int frond_profile_start(unsigned int mode, unsigned int interval, const char *label,
                                                   unsigned int length) {
    return frond_text_call(FROND_PROFILE_START, mode, interval, (unsigned int)label, length).status;
}

static __inline__ unsigned int frond_profile_stop(void) { return frond_call(FROND_PROFILE_STOP, 0, 0, 0, 0).status; }

static __inline__ unsigned int frond_profile_lap(const char *label, unsigned int length) {
    return frond_text_call(FROND_PROFILE_LAP, (unsigned int)label, length, 0, 0).status;
}

static __inline__ unsigned int frond_range_add(const void *start, unsigned int length, unsigned int tag,
                                               unsigned int generation) {
    return frond_call(FROND_RANGE_ADD, (unsigned int)start, length, tag, generation).status;
}

static __inline__ unsigned int frond_range_retire(unsigned int tag, unsigned int generation) {
    return frond_call(FROND_RANGE_RETIRE, tag, generation, 0, 0).status;
}

#endif /* FROND_CONSTANTS_ONLY */

#endif
