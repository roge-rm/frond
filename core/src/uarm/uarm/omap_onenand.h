#ifndef FROND_OMAP_ONENAND_H
#define FROND_OMAP_ONENAND_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

struct NAND;

class OmapOneNand {
public:
    static constexpr unsigned pageBytes = 2048, spareBytes = 64, pagesPerBlock = 64, blocks = 2048;
    static constexpr unsigned rawPageBytes = pageBytes + spareBytes;
    static constexpr size_t rawBytes = size_t(rawPageBytes) * pagesPerBlock * blocks;
    static constexpr size_t otpBytes = size_t(rawPageBytes) * pagesPerBlock;
    static constexpr uint32_t windowBytes = 0x20000;

    // An empty image prepares a controller for a backing attached by the caller.
    explicit OmapOneNand(std::vector<uint8_t> image, std::vector<uint8_t> otp = {});
    explicit OmapOneNand(uint8_t* raw);
    ~OmapOneNand();
    NAND* storage() const { return nand; }
    void powerOn() { reset(true); }
    void warmReset() { reset(false); }
    OmapOneNand(const OmapOneNand&) = delete;
    OmapOneNand& operator=(const OmapOneNand&) = delete;

    bool access(uint32_t offset, uint_fast8_t size, bool write, void* value);
    bool irq() const;

    uint64_t watchCycle = UINT64_MAX;  // Approximate cycle for the probe’s write log.
    bool readRegisters(uint32_t offset, unsigned size, void* value) const;
    const uint8_t* mainReadPage(uint32_t offset) const {
        return !readId && (offset == 0 || offset == 4096) ? mainWindow.data() + offset : nullptr;
    }

    // Only the resident BootRAM and DataRAM buffers are safe to read in a JIT run.
    bool readBuffer(uint32_t offset, unsigned size, void* value) {
        if (readId || (size != 1 && size != 2 && size != 4) || (offset & (size - 1))) return false;
        const auto* bytes = buffer(offset, size);
        if (!bytes) return false;
        std::memcpy(value, bytes, size);
        return true;
    }

private:
    friend struct Omap2420SnapshotCodec;
    friend struct Omap3430SnapshotCodec;
    void init(uint8_t* raw);
    enum class Protection : uint8_t { locked, unlocked, tight };
    uint8_t* buffer(uint32_t offset, unsigned size);
    uint16_t readWord(uint32_t word) const;
    void writeWord(uint32_t word, uint16_t value);
    void reset(bool powerOn);
    void command(uint16_t value);
    bool transferPage(bool program, bool spareOnly);
    void loadBootPage();
    bool setProtection(Protection protection);
    unsigned block() const { return addresses[0] & (blocks - 1); }

    std::vector<uint8_t> image;
    std::vector<uint8_t> otp;
    NAND* nand = nullptr;
    std::array<uint8_t, rawPageBytes> transfer{};
    static constexpr size_t bootMainBytes = 1024;
    alignas(4096) std::array<uint8_t, 8192> mainWindow{};
    std::array<uint8_t, 16> bootSpare{};
    std::array<std::array<uint8_t, spareBytes>, 2> dataSpare{};
    std::array<Protection, blocks> protection{};
    std::array<uint16_t, 8> addresses{};
    // 0x95 queues up to 63 blocks before 0x94 supplies the last one.
    std::array<uint16_t, 63> pendingErase{};
    uint16_t startBuffer = 0, lastCommand = 0, sysConfig1 = 0, sysConfig2 = 0;
    uint16_t status = 0, interrupt = 0, startBlock = 0;
    bool readId = false, otpMode = false, bootLoadPending = false;
};
#endif
