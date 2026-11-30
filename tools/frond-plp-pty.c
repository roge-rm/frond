#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

// ncpd expects modem lines even when the other end is an emulator. Supply them
// only for the PTY passed by frond-plp.py.
int ioctl(int fd, unsigned long request, ...) {
    va_list arguments;
    va_start(arguments, request);
    void* value = va_arg(arguments, void*);
    va_end(arguments);

    if (request == TIOCMGET || request == TIOCMSET) {
        const char* target = getenv("FROND_PLP_PTY");
        char tty[128];
        if (target && !ttyname_r(fd, tty, sizeof(tty)) && !strcmp(target, tty)) {
            if (!value) {
                errno = EFAULT;
                return -1;
            }
            if (request == TIOCMGET)
                *(int*)value = TIOCM_DTR | TIOCM_RTS | TIOCM_CAR | TIOCM_DSR | TIOCM_CTS;
            return 0;
        }
    }

    int (*systemIoctl)(int, unsigned long, ...) = dlsym(RTLD_NEXT, "ioctl");
    if (!systemIoctl) {
        errno = ENOSYS;
        return -1;
    }
    return systemIoctl(fd, request, value);
}
