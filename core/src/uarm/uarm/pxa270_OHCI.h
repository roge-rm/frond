#ifndef FROND_PXA270_OHCI_H
#define FROND_PXA270_OHCI_H

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include "RawPrintJob.h"

template <typename T> class SavestateLoader;
enum class ChunkType : uint32_t;
struct ArmMem;

class Pxa270Ohci {
   public:
    Pxa270Ohci(ArmMem* memory, std::function<void(bool)> irq,
               std::function<void()> reschedule);
    struct ExternalDma {
        std::function<bool(uint32_t, unsigned)> range;
        std::function<bool(uint32_t, void*, unsigned, bool)> access;
        // Ports on the root hub, 1 to 3. A device goes on the first.
        unsigned ports = 1;
    };
    // The SA-1101 (one port) and the S3C2442 (two) have the same OHCI registers, which their boards map.
    Pxa270Ohci(ExternalDma dma, std::function<void(bool)> irq, std::function<void()> reschedule);
    bool AccessRegister(unsigned index, bool write, uint32_t& value);
    void ResetController();
    struct ControllerState {
        std::array<uint32_t, 28> registers{};
        uint64_t nextFrame = 0, portResetAt = 0, doneAt = 0;
    };
    ControllerState CaptureControllerState() const;
    bool RestoreControllerState(const ControllerState& state);

    ~Pxa270Ohci();

    bool OpenDrive(const std::string& path);
    enum class Accessory { keyboard, mouse, printer };
    std::optional<Accessory> AttachedAccessory() const;
    bool AttachAccessory(Accessory type);
    bool Keyboard(uint8_t modifiers, uint8_t usage);
    void KeyboardKey(uint8_t usage, bool down);
    void ReleaseKeyboard();
    bool Mouse(uint8_t buttons, int8_t dx, int8_t dy);
    bool FinishPrint(RawPrintJob::Output output, void* context);
    void Eject();
    bool Attached() const { return drive || accessory; }
    void ResetMedia();
    int PeripheralPacket(unsigned address, unsigned endpoint, unsigned pid, bool toggle,
                         uint8_t* data, unsigned length);
    void SetBus(bool clockEnabled, bool portPowered, uint64_t now);
    void Tick(uint64_t now);
    uint64_t Wake() const;
    std::string Diagnostics() const;
    void MediaStateReplaced();
    std::function<void()> CaptureDriveState();
    void Load(SavestateLoader<ChunkType>& loader);
    template <typename T> void Save(T& state);

   private:
    struct UsbDrive;
    struct UsbAccessory;
    using RegisterArray = std::array<uint32_t, 28>;
    static bool Access(void*, uint32_t, uint_fast8_t, bool, void*);
    uint32_t Read(unsigned offset) const;
    void Write(unsigned offset, uint32_t value);
    void Reset();
    void SyncPort();
    void SyncIrq();
    void RunFrame();
    bool ServiceList(uint32_t& current, unsigned& budget, bool& foundTransfer);
    bool DmaRange(uint32_t address, unsigned size) const;
    bool Dma(uint32_t addr, void* data, unsigned size, bool write);
    bool Transfer(uint32_t start, uint32_t end, uint8_t* data, unsigned count, bool write);

    ArmMem* memory = nullptr;
    ExternalDma externalDma;
    unsigned portCount = 3, attachedPort = 22;
    uint32_t hubReset = 3 | (10u << 24);
    std::function<void(bool)> irq;
    std::function<void()> reschedule;
    RegisterArray registers{};
    std::unique_ptr<UsbDrive> drive;
    std::unique_ptr<UsbAccessory> accessory;
    bool clockEnabled = false, portPowered = false;
    uint64_t now = 0, nextFrame = 0, portResetAt = 0, doneAt = 0;
    uint64_t setupPackets = 0, sectorsRead = 0;
};

#endif
