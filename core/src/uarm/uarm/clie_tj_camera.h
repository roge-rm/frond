#ifndef FROND_CLIE_TJ_CAMERA_H
#define FROND_CLIE_TJ_CAMERA_H

#include <vector>

#include "camera_input.h"
#include "imx1_clie_board.h"
#include "imx1_clie_i2c.h"

// The camera of a CLIÉ TJ27 or TJ37: the sensor on the I2C bus with a host source for its picture, or the test
// pattern without one. The source isn't saved. Used on the emulator thread only.
class ClieTjCamera : public Imx1CameraPort {
   public:
    explicit ClieTjCamera(Imx1ClieI2c& i2c) : i2c(i2c) {}
    void setSource(const CameraSource* next) {
        if (source.disarm) source.disarm(source.context);
        source = next ? *next : CameraSource{};
        if (fences && source.fence) source.fence(source.context, true);
    }
    // Holds the source still while work that can be undone runs. Calls nest.
    void fence(bool on) {
        const bool before = fences;
        if (on) ++fences;
        else if (fences) --fences;
        if (before != bool(fences) && source.fence) source.fence(source.context, fences != 0);
    }
    uint64_t pictures() const { return sent; }

    void power(bool on) override { if (on != i2c.cameraPowered()) i2c.setCameraPower(on); }
    bool running() const override { return i2c.cameraPowered(); }
    const uint8_t* picture(uint64_t frame, uint32_t& bytes) override {
        const auto window = i2c.cameraWindow();
        const unsigned width = window.width / window.step & ~1u, height = window.height / window.step;
        bytes = width * height * 2;
        if (!bytes) return nullptr;
        const unsigned wholeWidth = 640 / window.step, wholeHeight = 480 / window.step;
        rgb.resize(size_t(wholeWidth) * wholeHeight * 3);
        if (fences || !source.pull || !source.pull(source.context, wholeWidth, wholeHeight, frame, rgb.data()))
            cameraTestPattern(wholeWidth, wholeHeight, frame, rgb.data());
        data.resize(bytes);
        uint8_t* out = data.data();
        const unsigned left = std::min(window.column / window.step, wholeWidth - width);
        const unsigned top = std::min(window.row / window.step, wholeHeight - height);
        for (unsigned y = 0; y < height; ++y) {
            const uint8_t* in = rgb.data() + (size_t(top + y) * wholeWidth + left) * 3;
            for (unsigned x = 0; x < width; x += 2, in += 6, out += 4) {
                int luma[2], cb[2], cr[2];
                cameraRgbToYcc(in, luma[0], cb[0], cr[0]);
                cameraRgbToYcc(in + 3, luma[1], cb[1], cr[1]);
                out[0] = uint8_t((cb[0] + cb[1] + 1) / 2);
                out[1] = uint8_t(luma[0]);
                out[2] = uint8_t((cr[0] + cr[1] + 1) / 2);
                out[3] = uint8_t(luma[1]);
            }
        }
        ++sent;
        return data.data();
    }

   private:
    Imx1ClieI2c& i2c;
    CameraSource source;
    unsigned fences = 0;
    uint64_t sent = 0;
    std::vector<uint8_t> rgb, data;
};

#endif
