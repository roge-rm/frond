#ifndef FROND_NEWTON_DOCK_PROTOCOL_H
#define FROND_NEWTON_DOCK_PROTOCOL_H

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "sync/SyncStream.h"

namespace frondNewton {
using Bytes = std::vector<uint8_t>;

constexpr uint32_t Tag(std::string_view value) {
    return (uint32_t(uint8_t(value[0])) << 24) | (uint32_t(uint8_t(value[1])) << 16) |
           (uint32_t(uint8_t(value[2])) << 8) | uint8_t(value[3]);
}

inline uint32_t ReadWord(const uint8_t* data) {
    return (uint32_t(data[0]) << 24) | (uint32_t(data[1]) << 16) | (uint32_t(data[2]) << 8) | data[3];
}

inline void AppendWord(Bytes& out, uint32_t value) {
    out.insert(out.end(), {uint8_t(value >> 24), uint8_t(value >> 16), uint8_t(value >> 8), uint8_t(value)});
}

inline Bytes Word(uint32_t value) {
    Bytes out;
    AppendWord(out, value);
    return out;
}

struct DockMessage {
    uint32_t command{};
    Bytes body;
};

class DockProtocol {
   public:
    enum class Mode : uint32_t { setup = 1, synchronise = 2, restore = 3, package = 4 };

    explicit DockProtocol(frondSync::SyncStream& stream) : stream(stream) {}
    bool Open(Mode mode, std::u16string_view password = {});
    bool Send(uint32_t command, const Bytes& body = {});
    bool Receive(DockMessage& message);
    bool Expect(uint32_t command, DockMessage& message);
    bool Result(int32_t& status);
    bool Result();
    bool Close();
    bool Dante() const { return dante; }
    const Bytes& NewtonInfo() const { return newtonInfo; }
    const std::string& Error() const { return error; }
    bool Fail(std::string message);

   private:
    bool ReadExactly(uint8_t* data, size_t size);
    bool OpenDante(Mode mode, std::u16string_view password);
    frondSync::SyncStream& stream;
    Bytes newtonInfo;
    std::string error;
    bool opened{}, dante{};
};

}  // namespace frondNewton
#endif
