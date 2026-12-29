#ifndef FROND_LINDA_MACHINE_H
#define FROND_LINDA_MACHINE_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "linda_cmt.h"
#include "linda_cover_io.h"
#include "linda_inner_io.h"

struct ArmCpu;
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
    bool loadDataFlash(const std::vector<uint8_t>& raw);
    const std::vector<uint8_t>* dataFlashImage() const;
    static std::size_t diskOnChipImageSize();
    bool loadDiskOnChip(std::vector<uint8_t> raw);
    const std::vector<uint8_t>& diskOnChipImage() const;
    uint32_t run(uint32_t limit, uint32_t stopPc);
    ArmCpu* cpu() const;
    uint64_t elapsed() const;
    bool dspDiagnosticChecksum(uint32_t& value) const;
    bool setInnerScanCode(uint8_t code, bool pressed);
    bool copyInnerFrame(LindaInnerIo::Frame& output) const;
    void setPowerInputs(LindaCmt::PowerInputs inputs);
    bool setCoverKey(KeyId key, bool pressed);
    void setLidClosed(bool closed);
    bool lidClosed() const;
    const lindaCover::Ram& coverRam() const;
    bool coverDisplayEnabled() const;

    bool mountMmc(bool locked);
    void unmountMmc();
    void setMmcDoorOpen(bool open);
    HostUartPort& cablePort();
    HostInfraredPort& infraredPort();

   private:
    struct Hardware;
    std::unique_ptr<Hardware> hardware;
};

#endif
