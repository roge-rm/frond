#pragma once

#include <cstdint>
#include <optional>
#include <cstddef>
#include <vector>

namespace frondRadio {

struct CmuxFrame {
    uint8_t address;
    uint8_t control;
    std::vector<uint8_t> payload;

    unsigned Channel() const { return address >> 2; }
    bool CommandFromInitiator() const { return address & 2; }
    uint8_t Type() const { return control & ~0x10; }
};

// Basic option of 3GPP 27.010. The length lets binary PPP data contain flag bytes.
class Cmux {
public:
    static constexpr uint8_t flag = 0xf9;
    static constexpr uint8_t sabm = 0x2f, ua = 0x63, disc = 0x43, dm = 0x0f;
    static constexpr uint8_t uih = 0xef;

    explicit Cmux(unsigned maximumPayload = 31) : maximumPayload(maximumPayload) {}

    std::optional<CmuxFrame> Receive(uint8_t byte);
    void Reset();
    static std::vector<uint8_t> Encode(uint8_t address, uint8_t control, const uint8_t* payload, size_t size);

    template <typename Helper>
    bool State(Helper& helper) {
        auto stageValue = static_cast<uint8_t>(stage);
        uint32_t size = frame.payload.size();
        helper.Do8(stageValue).Do32(length).Do8(fcs).Do8(receivedFcs)
            .Do8(frame.address).Do8(frame.control).Do32(size);
        if (stageValue > static_cast<uint8_t>(Stage::End) ||
            length > 32767 || size > maximumPayload || size > length) return false;
        frame.payload.resize(size);
        if (size) helper.DoBuffer(frame.payload.data(), size);
        stage = static_cast<Stage>(stageValue);
        return true;
    }

private:
    enum class Stage { Flag, Address, Control, Length, LongLength, Body, End };
    static uint8_t AdvanceFcs(uint8_t fcs, uint8_t byte);

    unsigned maximumPayload;
    Stage stage = Stage::Flag;
    unsigned length = 0;
    uint8_t fcs = 0xff;
    uint8_t receivedFcs = 0;
    CmuxFrame frame{};
};

}
