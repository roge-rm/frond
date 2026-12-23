#ifndef FROND_CLIE_NX_CAMERA_H
#define FROND_CLIE_NX_CAMERA_H

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

#include "camera_input.h"
#include "get_emu_time.h"
#include "hhe_camera_module.h"
#include "mmiodev_MemoryStickController.h"
#include "pxa_DMA.h"
#include "pxa_I2C.h"
#include "reschedule.h"

struct TG50uc;

// The camera port of the CLIÉ NX companion chip (0x14000058, 0x14000190 and 0x140001c0 to
// 0x140001d8) and the camera module on the PXA I2C bus. Runs on the emulator thread.
class ClieNxCamera : public MsCtrlrCameraPort {
   public:
    // megapixel is the NX80V's module, which picks its picture size in another register. usb is the NZ90's camera,
    // which sends its viewfinder here and takes its orders over USB.
    enum class Kind : uint8_t { vga, megapixel, usb };
    ClieNxCamera(PxaI2c* i2c, PxaDma* dma, TG50uc* uc, uint32_t base, GetEmuTime time,
                 Reschedule reschedule, Kind kind);
    ~ClieNxCamera() override;
    ClieNxCamera(const ClieNxCamera&) = delete;
    ClieNxCamera& operator=(const ClieNxCamera&) = delete;

    bool Access(uint32_t offset, unsigned size, bool write, void* buffer) override;
    bool Interrupt() const override { return (status & control & 0xf) != 0; }
    void Reset();
    // The chip and the module stay powered in sleep, only the frame in flight is lost.
    void SleepReset();
    void Periodic();
    bool TaskRequired() const { return (control & captureOn) != 0; }

    bool Powered() const;
    // What the camera sees now, from the source or the test pattern, as RGB24.
    void Picture(uint32_t w, uint32_t h, std::vector<uint8_t>& out);

    // The NZ90's camera says whether it is sending a viewfinder picture and whether its lines run right to left.
    void SetUsbCamera(std::function<bool()> isSending, std::function<bool()> isMirrored) {
        sending = std::move(isSending);
        mirrored = std::move(isMirrored);
    }

    void SetSource(const CameraSource* source);
    void FenceSource(bool fence);
    void DisarmSource();

    // The registers and the frame in flight. The source is host state and isn't included.
    template <typename H> void State(H& h) {
        h.Do16(interfaceControl).Do16(mode).Do16(status).Do16(control).Do16(format)
            .DoBuffer(fifo.data(), fifo.size()).Do32(head).Do32(count)
            .Do32(frameActive).Do32(width).Do32(height).Do32(pushed)
            .Do64(nextFrame).Do64(frameStart).Do64(frameNumber)
            .Do32(addressed).Do32(reading).Do32(addressSeen).Do32(replyIndex);
        module.State(h);
    }
    bool Valid() const;
    // After a load: draws the frame in flight again and raises the DMA request.
    void Resume();

   private:
    enum : uint16_t { frameEvent = 1u << 1, overrun = 1u << 3, frameComplete = 1u << 8,
                      captureOn = 1u << 11, flushFifo = 1u << 14, blockReset = 1u << 15,
                      dmaOn = 1u << 15 };
    static constexpr uint64_t frameNs = 66666667;  // about 15 frames a second
    static constexpr uint64_t activeNs = frameNs / 8 * 7;

    using Module = ClieCameraModule<16>;

    static uint_fast8_t I2c(void* context, ActionI2C action, uint_fast8_t value);
    static uint_fast8_t ValidBytes(void* context);
    uint64_t Now() const { return time.getTimeF(time.userdata); }
    void SensorSize(uint32_t& w, uint32_t& h) const;
    void Render();
    void Drop();
    void Deliver(uint64_t now);
    void Update();

    PxaI2c* i2c;
    PxaDma* dma;
    TG50uc* uc;
    GetEmuTime time;
    Reschedule reschedule;
    Kind kind;

    uint16_t interfaceControl{}, mode{}, status{}, control{}, format{};
    std::array<uint8_t, 1024> fifo{};
    uint32_t head{}, count{};
    uint32_t frameActive{}, width{}, height{}, pushed{};
    uint64_t nextFrame{}, frameStart{}, frameNumber{};
    uint32_t addressed{}, reading{}, addressSeen{}, replyIndex{};
    Module module;

    std::vector<uint8_t> rgb, pixels;
    CameraSource source{};
    std::function<bool()> sending, mirrored;
    unsigned fences{};
};

#endif
