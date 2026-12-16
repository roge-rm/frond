#ifndef FROND_MAEMO_GPU_GUEST_SOCKET_H
#define FROND_MAEMO_GPU_GUEST_SOCKET_H

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>

#include "wire.h"

#define FROND_GPU_SOCKET_DIR "/var/run/frond-gpu"
#define FROND_GPU_SOCKET FROND_GPU_SOCKET_DIR "/commands"

/* The server supplies the board client ID from the connection. */
struct FrondGpuReply {
    uint32_t status;
    uint32_t bytes;
};

static inline int gpu_receive(int fd, void* data, size_t size) {
    uint8_t* bytes = data;
    while (size) {
        const ssize_t got = recv(fd, bytes, size, 0);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return 0;
        bytes += got;
        size -= got;
    }
    return 1;
}

static inline int gpu_send(int fd, const void* data, size_t size) {
    const uint8_t* bytes = data;
    while (size) {
        const ssize_t sent = send(fd, bytes, size, MSG_NOSIGNAL);
        if (sent < 0 && errno == EINTR) continue;
        if (sent <= 0) return 0;
        bytes += sent;
        size -= sent;
    }
    return 1;
}

static inline int gpu_lengths_valid(const struct FrondGpuCommand* command) {
    return command->inputBytes <= FROND_GPU_BUFFER_BYTES - sizeof(*command) &&
           command->outputBytes <= FROND_GPU_BUFFER_BYTES;
}

#endif
