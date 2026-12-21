#ifndef FROND_P900_FLASH_H
#define FROND_P900_FLASH_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

class P900Flash {
   public:
    enum class Geometry { stacked, uniformDrive };
    explicit P900Flash(std::vector<uint8_t> bytes, Geometry geometry = Geometry::stacked);
    size_t size() const { return bytes.size(); }
    uint8_t* data() { return bytes.data(); }
    const std::vector<uint8_t>& image() const { return bytes; }
    template <typename A> void archive(A& a) {
        const bool drive = geometry == Geometry::uniformDrive;
        a.DoBuffer(bytes.data(), bytes.size()).DoEnum(mode, drive ? 8 : 7)
            .Do16(status).Do16(configuration).Do32(eraseAddress);
        a.Require(eraseAddress < bytes.size(), "NOR erase address");
        if (drive) {
            a.Do32(bufferAddress).Do8(bufferCount).Do8(bufferUsed)
                .DoBuffer(buffer.data(), buffer.size());
            a.Require(bufferCount <= buffer.size() && bufferUsed <= bufferCount &&
                          (mode != Mode::buffered ||
                           (validBuffer(bufferAddress, bufferCount) && !(bufferUsed & 1))),
                      "NOR program buffer");
        }
    }
    enum class Event { none, finishedWrite, clearedStatus };
    bool access(uint32_t offset, unsigned size, bool write, void* data, Event* event = nullptr);
    bool busy() const { return !(status & 0x80); }
    void setBusy(bool busy) { status = busy ? uint16_t(status & ~0x80) : uint16_t(status | 0x80); }

   private:
    enum class Mode { array, query, id, status, program, erase, configure, buffered };
    bool validBuffer(uint32_t address, unsigned count) const;
    bool bufferAccess(uint32_t offset, unsigned size, const void* data);
    std::array<uint8_t, 32> buffer{};
    uint32_t bufferAddress = 0;
    uint8_t bufferCount = 0, bufferUsed = 0;
    std::vector<uint8_t> bytes;
    Geometry geometry;
    Mode mode = Mode::array;
    uint16_t status = 0x80;
    uint16_t configuration = 0;
    uint32_t eraseAddress = 0;
};

#endif
