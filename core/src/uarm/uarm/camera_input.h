#ifndef _CAMERA_INPUT_H_
#define _CAMERA_INPUT_H_

#include <cstdint>

// A host picture source for a camera sensor. All calls run on the
// emulator thread. pull fills width x height RGB24 pixels (rows top down, R, G, B bytes) for
// guest frame number frame and returns false when it has no picture, so the core draws its
// test pattern instead; it must never block. fence freezes the source while checkpointed guest
// work runs (the core draws the pattern meanwhile); disarm closes it. Host sources are never
// session state and a fresh start or load has none.
struct CameraSource {
    void *context{};
    bool (*pull)(void *, uint32_t width, uint32_t height, uint64_t frame, uint8_t *rgb){};
    void (*fence)(void *, bool){};
    void (*disarm)(void *){};
};

// The pixels and frame timing that a sensor sends to the quick capture interface.
enum class CameraBusFormat : uint8_t { yuv422, rgb565, rgb555, rawBayer };

struct CameraSensorOutput {
    CameraBusFormat format;
    uint8_t yuvOrder;      // 0 YUYV, 1 YVYU, 2 UYVY, 3 VYUY
    uint16_t width, height;
    uint32_t frameNs;
};

// Full range BT.601 YCbCr as used by JFIF.
void cameraRgbToYcc(const uint8_t* pixel, int& y, int& cb, int& cr);

// The built-in test pattern: eight colour bars over the top 70%, a grey band with a white bar
// that moves one sixty-fourth of the width each frame, and the frame number in white on black
// along the bottom fifth. Laid out in fractions of the size, so every size shows the same picture.
void cameraTestPattern(uint32_t width, uint32_t height, uint64_t frame, uint8_t *rgb);

// The bar colours left to right, as RGB.
extern const uint8_t cameraTestPatternBars[8][3];

#endif
