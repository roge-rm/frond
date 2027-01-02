#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <string_view>
#include <utility>
#include <vector>

namespace frondModem {

class FaxModem {
public:
    using SavePage = std::function<bool(const std::vector<uint8_t>&)>;

    static constexpr size_t maxPageBytes = 2 << 20;
    virtual ~FaxModem() = default;
    bool CanOfferPage() const { return incoming.empty() && !OffHook(); }
    bool OfferPage(std::vector<uint8_t> page) {
        if (page.empty() || page.size() > maxPageBytes || !CanOfferPage()) return false;
        incoming = std::move(page);
        return true;
    }
    void Reset() {
        ringAt = 0;
        ResetClass();
    }
    virtual bool OffHook() const = 0;
    virtual bool PageMode() const = 0;
    virtual bool Command(std::string_view command, uint64_t now, std::deque<uint8_t>& output) = 0;
    virtual void Service(uint64_t now, std::deque<uint8_t>& output) = 0;
    virtual void PageByte(uint8_t byte, std::deque<uint8_t>& output) = 0;

protected:
    virtual void ResetClass() = 0;
    std::vector<uint8_t> incoming;

    void Ring(uint64_t now, std::deque<uint8_t>& output) {
        if (now < ringAt) return;
        constexpr auto ring = std::string_view("\r\nRING\r\n");
        output.insert(output.end(), ring.begin(), ring.end());
        ringAt = now + 2'000'000'000;
    }

    static void SendDataByte(std::deque<uint8_t>& output, uint8_t byte) {
        if (byte == 0x10) output.push_back(0x10);
        output.push_back(byte);
    }

private:
    uint64_t ringAt = 0;
};

}
