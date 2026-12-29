#ifndef FROND_P900_MACHINE_H
#define FROND_P900_MACHINE_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "memory_buffer.h"
#include "rita_board.h"

struct ArmCpu;
struct ArmMem;
struct ArmRam;
struct PatchDispatch;
struct PacePatch;
struct SystemState;
class HostByteLink;
namespace frondModem { class MRouterCable; }
namespace frondNet { class IpNetwork; }

class P900Machine {
   public:
    enum class Core { arm920t, arm926ejs };
    enum class Engine { exact, fast };
    enum class RamSize { mib16, mib32 };
    explicit P900Machine(std::vector<uint8_t> nor, Core core, Engine engine = Engine::fast,
                         RamSize ram = RamSize::mib16);
    ~P900Machine();
    P900Machine(const P900Machine&) = delete;
    P900Machine& operator=(const P900Machine&) = delete;
    void setOfflineSim(bool present) { board.setOfflineSim(present); }
    bool offlineSimPresent() const { return board.offlineSimPresent(); }
    bool init();
    bool mountDoc(std::vector<uint8_t> image);
    bool mountNorDrive(std::vector<uint8_t> image);
    bool saveState(std::vector<uint8_t>& out, std::string& why, bool externalStick = false);
    static std::unique_ptr<P900Machine> reopen(std::vector<uint8_t> nor, std::vector<uint8_t> disk,
                                             Core core, Engine engine, const uint8_t* data,
                                             size_t size, std::string& why,
                                             RamSize ram = RamSize::mib16, RitaBoard* mediaSource = nullptr,
                                             bool swapStick = false);
    // A soft reboot retains C: and NOR changes. Master reset supplies the original C: image.
    std::unique_ptr<P900Machine> reset(const std::vector<uint8_t>* factoryDisk = nullptr,
                                       std::string* error = nullptr, bool moveStick = false);
    uint32_t run(uint32_t limit, uint32_t stopPc);
    std::string ramDigest() const;
    // The caller owns the network and keeps it alive until the cable is disconnected.
    bool connectMRouter(frondNet::IpNetwork& network, bool pcConnect = false);
    void disconnectMRouter();
    bool mRouterIpOpen() const;
    bool restartAsked();
    bool connectSerial(const std::string& spec, std::string& endpoint, std::string& why);
    void disconnectSerial();
    ArmCpu* cpu() const { return processor; }
    RitaBoard& hardware() { return board; }
    const RitaBoard& hardware() const { return board; }
    uint64_t elapsed() const { return clocks; }
    bool clockSleeping() const { return powerWaiting; }

   private:
    static void mRouterTransmit(void* context, uint8_t value, uint64_t clocks);
    void pollMRouter();
    static void serialTransmit(void* context, uint8_t value, uint64_t clocks);
    void pollSerial();
    bool powerWaiting = false;
    RitaBoard board;
    Core model;
    Engine engine;
    RamSize ram;
    MemoryBuffer sram{}, dram{};
    ArmMem* mem = nullptr;
    ArmRam* sramMap = nullptr;
    ArmRam* dramMap = nullptr;
    ArmCpu* processor = nullptr;
    PatchDispatch* patches = nullptr;
    PacePatch* pace = nullptr;
    SystemState* state = nullptr;
    std::unique_ptr<frondModem::MRouterCable> mRouter;
    std::unique_ptr<HostByteLink> serial;
    uint64_t serialPeer = 0;
    uint8_t serialInputs = 0;
    uint64_t nextCablePoll = 0;
    uint64_t clocks = 0;
    bool skipWait = true;
    bool irq = false, fiq = false;
    uint32_t originalNor = 0, originalDisk = 0;
};

#endif
