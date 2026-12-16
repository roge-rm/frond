#ifndef FROND_MAEMO_GPU_HOST_H
#define FROND_MAEMO_GPU_HOST_H

#include <cstddef>
#include <cstdint>
#include <memory>

namespace maemo_gpu {
class Renderer;

using PresentFrame = void (*)(void*, uint32_t, unsigned, unsigned, const uint8_t*);
std::unique_ptr<Renderer> createHostRenderer(PresentFrame present = nullptr, void* context = nullptr);

}  // namespace maemo_gpu

#endif
