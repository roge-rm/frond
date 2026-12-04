#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "sibo_asic9.h"

namespace sibo {

enum class SsdType : uint8_t { ram, flash1, flash2, rom };

const char* ssdTypeName(SsdType type);
bool ssdSizeSupported(SsdType type, unsigned kib);

// Pack bytes are formatted by the guest. The host header records the chip type.
class Ssd final : public SerialSlave {
public:
    explicit Ssd(const Asic9& asic) : clock(&asic) {}
    ~Ssd() override;
    Ssd(const Ssd&) = delete;
    Ssd& operator=(const Ssd&) = delete;

    static bool create(const std::filesystem::path& path, SsdType type, unsigned kib, std::string& error);
    static bool import(const std::filesystem::path& path, const std::filesystem::path& source,
                       SsdType type, std::string& error);
    bool isAcornSpell() const;
    bool saveCopy(const std::filesystem::path& path, std::string& error) const;
    bool loadAcornSpell(const std::filesystem::path& path, std::string& error);
    bool load(const std::filesystem::path& path, std::string& error);
    bool flush(std::string& error);
    void reset(const Asic9& asic);
    bool inserted() const { return !image.empty(); }
    bool writePending() const;
    unsigned kib() const { return image.size() / 1024; }
    SsdType type() const { return kind; }
    std::string name() const { return file.stem().string(); }

    void transmit(Frame frame, uint8_t value) override;
    uint8_t receive() override;

private:
    struct FlashChip {
        uint8_t command = 0xff, errors = 0;
        uint64_t readyAt = 0;
    };

    const Asic9* clock;
    int lockFd = -1;
    std::filesystem::path file;
    std::vector<uint8_t> image;
    std::array<FlashChip, 4> chips{};
    SsdType kind = SsdType::ram;
    unsigned chipShift = 0, chipCount = 0;
    bool changed = false, backedUp = false;

    uint32_t address = 0;
    uint8_t control = 0, addressBytes = 0, mode = 0, counter = 0;
    bool asic5 = false, programVoltage = false;

    uint8_t info() const;
    void resetBus();
    void increment();
    uint32_t offset() const;
    uint8_t read(uint32_t offset) const;
    void write(uint32_t offset, uint8_t value);
};

}
