#define _GNU_SOURCE
#include "guest_socket.h"

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

enum { max_clients = 8 };

static volatile uint8_t* buffer;
static volatile uint32_t* control;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned clients;

static void copy_to_device(size_t offset, const void* data, size_t size) {
    volatile uint8_t* dst = buffer + offset;
    const uint8_t* src = data;
    while (size >= sizeof(uint32_t)) {
        uint32_t word;
        memcpy(&word, src, sizeof(word));
        *(volatile uint32_t*)dst = word;
        src += sizeof(word);
        dst += sizeof(word);
        size -= sizeof(word);
    }
    while (size--) *dst++ = *src++;
}

static void copy_from_device(void* data, size_t size) {
    const volatile uint8_t* src = buffer;
    uint8_t* dst = data;
    while (size >= sizeof(uint32_t)) {
        const uint32_t word = *(const volatile uint32_t*)src;
        memcpy(dst, &word, sizeof(word));
        src += sizeof(word);
        dst += sizeof(word);
        size -= sizeof(word);
    }
    while (size--) *dst++ = *src++;
}

static uint32_t submit(const struct FrondGpuCommand* command, const void* input, void* output) {
    pthread_mutex_lock(&lock);
    copy_to_device(0, command, sizeof(*command));
    copy_to_device(sizeof(*command), input, command->inputBytes);
    __asm__ volatile("dmb sy" ::: "memory");
    control[FROND_GPU_SUBMIT / 4] = command->inputBytes + sizeof(*command);
    __asm__ volatile("dmb sy" ::: "memory");
    const uint32_t status = control[FROND_GPU_RESULT / 4];
    if (status == FROND_GPU_OK) copy_from_device(output, command->outputBytes);
    pthread_mutex_unlock(&lock);
    return status;
}

static void* serve(void* arg) {
    const int fd = (int)(intptr_t)arg;
    const struct FrondGpuCommand open = {FROND_GPU_OPEN, 0, 0, sizeof(uint32_t)};
    uint32_t client = 0;
    const uint32_t status = submit(&open, NULL, &client);
    const struct FrondGpuReply hello = {status, 0};
    if (status == FROND_GPU_OK) {
        struct ucred credentials;
        socklen_t length = sizeof(credentials);
        if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &length) == 0) {
            printf("Frond graphics client %u pid %d\n", client, credentials.pid);
            fflush(stdout);
        }
    }
    uint8_t* data = NULL;
    size_t capacity = 0;
    if (gpu_send(fd, &hello, sizeof(hello)) && status == FROND_GPU_OK) {
        struct pollfd active = {fd, POLLIN, 0};
        int ready;
        do {
            ready = poll(&active, 1, -1);
            if (ready <= 0 || !(active.revents & POLLIN)) continue;
            struct FrondGpuCommand command;
            if (!gpu_receive(fd, &command, sizeof(command)) || !gpu_lengths_valid(&command) ||
                command.client || command.opcode == FROND_GPU_OPEN || command.opcode == FROND_GPU_CLOSE ||
                command.opcode == FROND_GPU_RESET)
                break;
            size_t required = command.inputBytes > command.outputBytes ? command.inputBytes : command.outputBytes;
            if (required > capacity) {
                void* expanded = realloc(data, required);
                if (!expanded) break;
                data = expanded;
                capacity = required;
            }
            if (!gpu_receive(fd, data, command.inputBytes)) break;
            command.client = client;
            const uint32_t result = submit(&command, data, data);
            const struct FrondGpuReply reply = {result, result == FROND_GPU_OK ? command.outputBytes : 0};
            if (!gpu_send(fd, &reply, sizeof(reply)) || !gpu_send(fd, data, reply.bytes)) break;
        } while (ready > 0 || (ready < 0 && errno == EINTR));
    }
    if (client) {
        const struct FrondGpuCommand close_client = {FROND_GPU_CLOSE, client, 0, 0};
        submit(&close_client, NULL, NULL);
    }
    close(fd);
    free(data);
    pthread_mutex_lock(&lock);
    --clients;
    pthread_mutex_unlock(&lock);
    return NULL;
}

int main(void) {
    const int devmem = open("/dev/mem", O_RDWR | O_SYNC);
    if (devmem < 0) { perror("opening guest /dev/mem"); return 1; }
    buffer = mmap(NULL, FROND_GPU_BUFFER_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED,
                  devmem, FROND_GPU_BUFFER_ADDRESS);
    control = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, devmem, FROND_GPU_CONTROL_ADDRESS);
    close(devmem);
    if (buffer == MAP_FAILED || control == MAP_FAILED) { perror("mapping Frond graphics"); return 1; }
    if (control[FROND_GPU_ID / 4] != FROND_GPU_SIGNATURE || control[FROND_GPU_ABI / 4] != FROND_GPU_VERSION) {
        fputs("Frond graphics device or protocol unavailable\n", stderr);
        return 1;
    }

    const struct passwd* user = getpwnam("user");
    if (!user) { fputs("Maemo desktop user unavailable\n", stderr); return 1; }
    if (mkdir(FROND_GPU_SOCKET_DIR, 0755) == -1 && errno != EEXIST) {
        perror("creating Frond graphics socket directory");
        return 1;
    }
    // /var/run is root-owned. Lock this directory before replacing a stale socket.
    const int directory = open(FROND_GPU_SOCKET_DIR, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (directory == -1 || flock(directory, LOCK_EX | LOCK_NB) ||
        (unlinkat(directory, "commands", 0) == -1 && errno != ENOENT)) {
        perror("locking Frond graphics socket directory");
        return 1;
    }
    const int server = socket(AF_UNIX, SOCK_STREAM, 0);
    const struct sockaddr_un endpoint = {AF_UNIX, FROND_GPU_SOCKET};
    const mode_t previous = umask(0117);
    if (server < 0 || bind(server, (const struct sockaddr*)&endpoint, sizeof(endpoint)) ||
        chown(FROND_GPU_SOCKET, 0, user->pw_gid) || listen(server, max_clients)) {
        perror("Frond graphics socket");
        return 1;
    }
    umask(previous);
    const struct FrondGpuCommand reset = {FROND_GPU_RESET, 0, 0, 0};
    if (submit(&reset, NULL, NULL) != FROND_GPU_OK) return 1;
    fputs("Frond graphics ready\n", stdout);
    fflush(stdout);
    pthread_attr_t detached;
    if (pthread_attr_init(&detached) || pthread_attr_setdetachstate(&detached, PTHREAD_CREATE_DETACHED)) return 1;
    for (;;) {
        const int fd = accept(server, NULL, NULL);
        if (fd < 0) {
            if (errno == EINTR) continue;
            perror("accepting a graphics client");
            return 1;
        }
        struct ucred credentials;
        socklen_t length = sizeof(credentials);
        const struct timeval timeout = {10, 0};
        if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &length) ||
            (credentials.uid != 0 && credentials.uid != user->pw_uid) ||
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) ||
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout))) {
            close(fd);
            continue;
        }
        pthread_t thread;
        pthread_mutex_lock(&lock);
        if (clients == max_clients || pthread_create(&thread, &detached, serve, (void*)(intptr_t)fd))
            close(fd);
        else
            ++clients;
        pthread_mutex_unlock(&lock);
    }
}
