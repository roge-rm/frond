#ifndef FROND_MAEMO_GPU_GUEST_CLIENT_H
#define FROND_MAEMO_GPU_GUEST_CLIENT_H

#include "wire.h"

#define FROND_GPU_LOCAL_CONTEXTS 32u
#define FROND_GPU_MAX_ATTRIBUTES 8u

int frond_gpu_connect(void);
void frond_gpu_disconnect(void);
uint32_t frond_gpu_call(uint32_t opcode, const void* input, uint32_t input_bytes,
                        void* output, uint32_t output_bytes);

struct FrondGpuAttrib {
    unsigned enabled, components, type, normalized, stride;
    const void* data;
};

struct FrondGpuAttrib* frond_gpu_vertex_arrays(void);
void frond_gpu_select_context(uint32_t id);
void frond_gpu_forget_context(uint32_t id);

#endif
