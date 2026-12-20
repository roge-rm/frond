#pragma once

#include <array>
#include <cstdint>

namespace MagicCap {

class MagicBusKeyboard {
   public:
    void reset();
    void setAttached(bool value);
    bool attached() const { return connected; }
    bool interrupt() const { return irq; }

    bool key(uint8_t usage, bool down);
    void writeControl(uint16_t value);
    void writeCommandHigh(uint8_t value);
    void writeCommand(uint8_t value);
    bool receiving() const { return replyRead < replySize || finishClocks; }
    bool dmaRequested() const { return replyRead < replySize && (control & 15) == 15; }
    uint16_t readData(uint16_t divider);
    unsigned idleClocks(unsigned grant) const;
    bool advance(unsigned clocks);

    template <typename Archive> void session(Archive& archive) {
        archive.DoBool(connected).DoBool(irq).DoBool(started).DoBool(hasHeader).DoBool(powered)
            .DoBool(keyPacket).Do8(address).Do8(header).Do16(control).DoEnum(selected, 3).Do32(finishClocks)
            .Do8(replyRead).Do8(replySize).DoBuffer(reply.data(), reply.size())
            .Do8(keyHead).Do8(keySize).DoBuffer(keys.data(), keys.size())
            .Require(address <= 6 && replyRead <= replySize && replySize <= reply.size() &&
                         !(replyRead & 1) && !(replySize & 1) && finishClocks <= 0x80000 &&
                         keyHead < keys.size() && keySize <= keys.size(),
                     "Magic Bus keyboard");
    }

   private:
    enum class Reply { keys, id, info };

    void execute(uint8_t command);
    void queueReply(const uint8_t* bytes, unsigned size);
    void queueKeys();

    bool connected{};
    bool irq{};
    bool started{};
    bool hasHeader{};
    bool powered{};
    bool keyPacket{};
    uint8_t address{};
    uint8_t header{};
    uint16_t control{};
    Reply selected{Reply::keys};
    unsigned finishClocks{};
    std::array<uint8_t, 84> reply{};
    uint8_t replyRead{};
    uint8_t replySize{};
    std::array<uint8_t, 64> keys{};
    uint8_t keyHead{};
    uint8_t keySize{};
};

}  // namespace MagicCap
