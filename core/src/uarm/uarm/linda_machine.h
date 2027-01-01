#ifndef FROND_LINDA_MACHINE_H
#define FROND_LINDA_MACHINE_H

#include <array>
#include <functional>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "audio_input.h"
#include "linda_cmt.h"
#include "linda_cover_io.h"
#include "linda_inner_io.h"

struct ArmCpu;
struct AudioQueue;
class HostUartPort;
class HostInfraredPort;

class LindaMachine {
   public:
    enum class Model { nokia9210, nokia9210i };
    enum class Engine { exact, fast };
    enum class DocBoot { millennium, mobile };

    explicit LindaMachine(std::vector<uint8_t> nor, Model model, Engine engine = Engine::exact,
                          DocBoot docBoot = DocBoot::millennium);
    ~LindaMachine();
    LindaMachine(const LindaMachine&) = delete;
    LindaMachine& operator=(const LindaMachine&) = delete;

    bool init();
    bool restart();
    bool saveState(std::vector<uint8_t>& out, std::string& error);
    // Mount the saved card first. Loading replaces the CPU, so attach clients afterwards.
    bool loadState(const std::vector<uint8_t>& in, std::string& error, bool cardSwapped = false);
    // Includes the phone's permanent memory journal, which can change after boot.
    const std::vector<uint8_t>& norImage() const;
    bool storageReady() const;
    bool loadDataFlash(const std::vector<uint8_t>& raw);
    const std::vector<uint8_t>* dataFlashImage() const;
    static std::size_t diskOnChipImageSize();
    bool loadDiskOnChip(std::vector<uint8_t> raw);
    const std::vector<uint8_t>& diskOnChipImage() const;
    uint32_t run(uint32_t limit, uint32_t stopPc);
    using Trace = void (*)(ArmCpu*, uint64_t, void*);
    uint32_t runWithTrace(uint32_t limit, uint32_t stopPc, Trace trace, void* context);
    ArmCpu* cpu() const;
    uint64_t elapsed() const;
    bool dspDiagnosticChecksum(uint32_t& value) const;
    // Signed 8 kHz mono, delivered on the emulation thread every 20 ms during playback.
    using PcmBlock = std::array<int16_t, 160>;
    using Playback = std::function<void(const PcmBlock&)>;
    void setPlayback(Playback output);
    void setAudioQueue(AudioQueue* queue);
    void setMicrophoneSource(const AudioInputSource* source);
    void setMicrophoneFenced(bool fenced);
    AudioInputDemand microphoneDemand() const;
    bool setKey(KeyId key, bool pressed);
    bool setInnerScanCode(uint8_t code, bool pressed);
    bool copyInnerFrame(LindaInnerIo::Frame& output) const;
    void setPowerInputs(LindaCmt::PowerInputs inputs);
    bool setCoverKey(KeyId key, bool pressed);
    void setLidClosed(bool closed);
    bool lidClosed() const;
    const lindaCover::Ram& coverRam() const;
    bool coverDisplayEnabled() const;
    bool copyCoverFrame(LindaCmt::CoverFrame& output) const;

    bool mountMmc(bool locked);
    bool mmcInserted() const;
    void protectMmc(bool locked);
    void unmountMmc();
    void setMmcDoorOpen(bool open);
    HostUartPort& cablePort();
    HostInfraredPort& infraredPort();

   private:
    struct Hardware;
    void replaceHardware(std::unique_ptr<Hardware> next);
    std::unique_ptr<Hardware> hardware;
};

#endif
