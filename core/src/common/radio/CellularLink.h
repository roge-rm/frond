#pragma once

#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace frondRadio {

enum class CellularSignal : uint8_t { Sms = 1, Call, Answer, HangUp, Voice };

struct CellularPacket {
    CellularSignal signal;
    std::vector<uint8_t> data;
};

class CellularLink {
public:
    virtual ~CellularLink() = default;
    virtual bool Send(CellularSignal signal, const std::vector<uint8_t>& data = {}) = 0;
    virtual bool Receive(CellularPacket& packet) = 0;
    virtual std::string_view Line() const = 0;
    virtual std::string_view PeerLine() const = 0;

    // Each end binds its own localhost port and accepts only the other end.
    static std::unique_ptr<CellularLink> Local(std::string_view ports);
    static std::unique_ptr<CellularLink> TestLine();
};

}
