#ifndef FROND_HELEN_MACHINE_H
#define FROND_HELEN_MACHINE_H

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "mmiodev_DiskOnChip.h"
#include "nand.h"
#include "nokia_cmt.h"
#include "helen_omap1510.h"

// Nokia's "Helen" board, the OMAP1510 side of the 9300, 9300i and 9500. The core runs from SDRAM, so
// it is copied to where the boot loader leaves it and started there.
class HelenMachine {
   public:
    enum class Model { nokia9300, nokia9500, nokia9300i };
    enum class Engine { exact, fast };

    static constexpr uint32_t coreAddress = 0x10600000;
    // The boot loader leaves 4 KB of version records here. Zeroed, they name nothing.
    static constexpr uint32_t loaderRecord = 0x13800000;

    ~HelenMachine();
    // disk is the DiskOnChip's raw image (HelenDoc::MakeImage or one diskImage gave). Without one the
    // socket is empty. Null if the core or the disk doesn't fit or the engine can't start.
    static std::unique_ptr<HelenMachine> create(Model model, std::vector<uint8_t> core, Engine engine,
                                                std::vector<uint8_t> disk = {});

    // The whole machine, with the disk as its changed pages only. False with a reason if it has stopped.
    bool saveState(std::vector<uint8_t>& out, std::string& why) const;
    // A machine from saveState and the core and disk that one was created with, in either engine.
    static std::unique_ptr<HelenMachine> reopen(Model model, std::vector<uint8_t> core, Engine engine,
                                                std::vector<uint8_t> disk, const uint8_t* data, size_t size,
                                                std::string& why);
    // Starts again from the boot loader, as when the guest asks for it. The disk, the clocks and what the
    // phone remembers stay.
    void restart();
    unsigned restarts() const { return restartCount; }

    // The DiskOnChip with everything the guest wrote. The firmware files never change.
    std::vector<uint8_t> diskImage() const;
    // The MMC card in card store 0 goes into the slot or comes out. False if its size doesn't fit one.
    // It stays in over a restart. The slot is under the battery cover, so that comes off for a second.
    bool insertCard(bool locked);
    void ejectCard();
    void protectCard(bool locked);
    bool cardPresent() const;
    // Sound out and in. Both stay set over a restart. Null for none, and the owner keeps them.
    void setAudioQueue(AudioQueue* queue);
    void setMicrophoneSource(const AudioInputSource* source);
    void setMicrophoneFenced(bool fenced);
    AudioInputDemand microphoneDemand() const { return soc->microphoneDemand(); }
    // Prints each page read to stderr.
    void traceDisk() { if (disk) disk->SetTrace(true); }

    // hardware() is replaced at a restart, and its clock starts from 0 again. elapsed() carries on.
    HelenOmap1510& hardware() { return *soc; }
    const HelenOmap1510& hardware() const { return *soc; }
    void setInfraredHooks(const SerialHostHooks* hooks);
    uint64_t elapsed() const { return past + soc->cycles(); }
    NokiaCmt& phone() { return cmt; }
    void pressPowerKey(bool down) { cmt.services().powerKey(down, soc->cycles()); }
    ArmCpu* cpu() const { return soc->cpu(); }
    void setTrace(HelenOmap1510::Trace trace, void* context);
    // Runs to an elapsed clock, or until the hardware stops at an address nothing answers.
    bool run(uint64_t until);
    // One instruction, or a whole wait for interrupt up to the elapsed clock.
    bool step(uint64_t until);
    const HelenOmap1510::Access& fault() const { return lastFault; }

   private:
    HelenMachine(const HelenOmap1510Board& board, std::vector<uint8_t> core, Engine engine);
    static void observe(void* context, const HelenOmap1510::Access& access);
    template <class A> void archive(A& a);
    template <class A> void archiveSound(A& a);

    bool start();
    void openCover();
    void closeCover();
    bool insertDisk(std::vector<uint8_t> image);

    const HelenOmap1510Board& board;
    SerialHostHooks infraredHooks{};
    const std::vector<uint8_t> core;
    const Engine engine;
    uint32_t coreCheck = 0, diskCheck = 0;
    std::array<uint8_t, 4096> diskPage{};
    uint32_t diskPageDirty = 0;
    NAND* nand = nullptr;
    std::unique_ptr<DiskOnChip> disk;
    NokiaCmt cmt;
    std::unique_ptr<HelenOmap1510> soc;
    // Clocks before the last restart.
    uint64_t past = 0;
    uint32_t restartCount = 0;
    bool cardLocked = false;
    AudioQueue* audioQueue = nullptr;
    const AudioInputSource* microphone = nullptr;
    bool microphoneFenced = false;
    // The elapsed clock the battery cover goes back on at.
    uint64_t coverAt = UINT64_MAX;
    HelenOmap1510::Trace trace = nullptr;
    void* traceContext = nullptr;
    HelenOmap1510::Access lastFault{};
};

#endif
