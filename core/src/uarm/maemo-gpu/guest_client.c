#include "guest_client.h"
#include "guest_socket.h"

#include <fcntl.h>
#include <string.h>
#include <pthread.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

static pthread_once_t once = PTHREAD_ONCE_INIT;
static pthread_key_t connection_key;
static int key_ready;

static void close_connection(void* value) { close((int)(intptr_t)value - 1); }
static void create_key(void) { key_ready = pthread_key_create(&connection_key, close_connection) == 0; }

static int connection(void) {
    if (pthread_once(&once, create_key) != 0 || !key_ready) return -1;
    return (int)(intptr_t)pthread_getspecific(connection_key) - 1;
}

int frond_gpu_connect(void) {
    if (connection() >= 0) return 1;
    if (!key_ready) return 0;
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return 0;
    const struct sockaddr_un address = {AF_UNIX, FROND_GPU_SOCKET};
    const struct timeval timeout = {10, 0};
    struct FrondGpuReply reply;
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) == -1 ||
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) ||
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) ||
        connect(fd, (const struct sockaddr*)&address, sizeof(address)) ||
        !gpu_receive(fd, &reply, sizeof(reply)) ||
        reply.status != FROND_GPU_OK || reply.bytes ||
        pthread_setspecific(connection_key, (void*)(intptr_t)(fd + 1))) {
        close(fd);
        return 0;
    }
    return 1;
}

void frond_gpu_disconnect(void) {
    const int fd = connection();
    if (fd < 0) return;
    close(fd);
    pthread_setspecific(connection_key, NULL);
}

uint32_t frond_gpu_call(uint32_t opcode, const void* input, uint32_t input_bytes,
                        void* output, uint32_t output_bytes) {
    const int fd = connection();
    if (fd < 0) return FROND_GPU_UNAVAILABLE;
    const struct FrondGpuCommand command = {opcode, 0, input_bytes, output_bytes};
    if (!gpu_lengths_valid(&command)) return FROND_GPU_BAD_SIZE;
    struct FrondGpuReply reply;
    if (!gpu_send(fd, &command, sizeof(command)) || !gpu_send(fd, input, input_bytes) ||
        !gpu_receive(fd, &reply, sizeof(reply)) ||
        reply.bytes != (reply.status == FROND_GPU_OK ? output_bytes : 0) ||
        !gpu_receive(fd, output, reply.bytes)) {
        frond_gpu_disconnect();
        return FROND_GPU_UNAVAILABLE;
    }
    return reply.status;
}

static __thread struct {
    uint32_t id;
    struct FrondGpuAttrib attribs[FROND_GPU_MAX_ATTRIBUTES];
} attrib_slots[FROND_GPU_LOCAL_CONTEXTS];
static __thread struct FrondGpuAttrib* current_attribs;

struct FrondGpuAttrib* frond_gpu_vertex_arrays(void) { return current_attribs; }

void frond_gpu_forget_context(uint32_t id) {
    for (unsigned i = 0; id && i < FROND_GPU_LOCAL_CONTEXTS; ++i)
        if (attrib_slots[i].id == id) {
            if (current_attribs == attrib_slots[i].attribs) current_attribs = NULL;
            memset(attrib_slots + i, 0, sizeof(attrib_slots[i]));
            return;
        }
}

void frond_gpu_select_context(uint32_t id) {
    current_attribs = NULL;
    unsigned free_slot = FROND_GPU_LOCAL_CONTEXTS;
    for (unsigned i = 0; id && i < FROND_GPU_LOCAL_CONTEXTS; ++i) {
        if (attrib_slots[i].id == id) { current_attribs = attrib_slots[i].attribs; return; }
        if (!attrib_slots[i].id) free_slot = i;
    }
    if (free_slot < FROND_GPU_LOCAL_CONTEXTS) {
        attrib_slots[free_slot].id = id;
        current_attribs = attrib_slots[free_slot].attribs;
    }
}
