#ifndef FROND_HELEN_MACHINE_H
#define FROND_HELEN_MACHINE_H

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "mmiodev_DiskOnChip.h"
#include "nand.h"
#include "nokia_cmt.h"
#include "soc_OMAP1510.h"

// Nokia's "Helen" board, the OMAP1510 side of the 9300, 9300i and 9500. The core runs from SDRAM, so
// it is copied to where the boot loader leaves it and started there.
class HelenMachine {
   public:
    enum class Model { nokia9300 };
    enum class Engine { exact, fast };

    static constexpr uint32_t coreAddress = 0x10600000;
    // The boot loader leaves 4 KB of version records here. Zeroed, they name nothing.
    static constexpr uint32_t loaderRecord = 0x13800000;

    ~HelenMachine();
    // disk is the DiskOnChip's raw image (HelenDoc::MakeImage or one diskImage gave). Without one the
    // socket is empty. Null if the core or the disk doesn't fit or the engine can't start.
    static std::unique_ptr<HelenMachine> create(Model model, const std::vector<uint8_t>& core, Engine engine,
                                                std::vector<uint8_t> disk = {});

    // The DiskOnChip with everything the guest wrote. The firmware files never change.
    std::vector<uint8_t> diskImage() const;
    // Prints each page read to stderr.
    void traceDisk() { if (disk) disk->SetTrace(true); }

    Omap1510& hardware() { return soc; }
    NokiaCmt& phone() { return cmt; }
    ArmCpu* cpu() const { return soc.cpu(); }
    void setTrace(Omap1510::Trace trace, void* context);
    // Runs to a clock, or until the hardware stops at an address nothing answers.
    bool run(uint64_t until);
    // One instruction, or a whole wait for interrupt up to the clock.
    bool step(uint64_t until);
    const Omap1510::Access& fault() const { return lastFault; }

   private:
    explicit HelenMachine(const Omap1510Board& board);
    static void observe(void* context, const Omap1510::Access& access);

    bool insertDisk(std::vector<uint8_t> image);

    std::array<uint8_t, 4096> diskPage{};
    uint32_t diskPageDirty = 0;
    NAND* nand = nullptr;
    std::unique_ptr<DiskOnChip> disk;
    NokiaCmt cmt;
    Omap1510 soc;
    Omap1510::Trace trace = nullptr;
    void* traceContext = nullptr;
    Omap1510::Access lastFault{};
};

#endif
