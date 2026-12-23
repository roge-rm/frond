#ifndef FROND_IMX1_I2C_EEPROM_H
#define FROND_IMX1_I2C_EEPROM_H

#include <array>

#include "imx1_i2c.h"
#include "machine_state_archive.h"

// A 24C02-type EEPROM at 0x50: 256 bytes, written in pages of 16 that wrap inside the page. A write is stored as each
// byte arrives and the write cycle takes no time. Other addresses get no acknowledge.
class Imx1I2cEeprom : public Imx1I2cBus {
   public:
    using Image = std::array<uint8_t, 256>;
    Imx1I2cEeprom() { bytes.fill(0xff); }
    const Image& image() const { return bytes; }
    void setImage(const Image& image) { bytes = image; }

    void signal(const Imx1I2cTransfer& transfer) override {
        if (transfer.phase == Imx1I2cPhase::stop) state = State::idle;
        else if (transfer.phase == Imx1I2cPhase::start || transfer.phase == Imx1I2cPhase::repeatedStart) state = State::address;
    }
    Imx1I2cReply transfer(const Imx1I2cTransfer& transfer) override {
        constexpr Imx1I2cReply nack{Imx1I2cResponse::nack, 0};
        switch (transfer.phase) {
            case Imx1I2cPhase::address:
                if (transfer.address != 0x50) { state = State::idle; return nack; }
                state = transfer.read ? State::reading : State::offset;
                return {Imx1I2cResponse::ack, 0};
            case Imx1I2cPhase::transmit:
                if (state == State::offset) {
                    cursor = transfer.byte;
                    state = State::writing;
                } else if (state == State::writing) {
                    bytes[cursor] = transfer.byte;
                    cursor = uint8_t((cursor & 0xf0) | ((cursor + 1) & 15));
                } else return nack;
                return {Imx1I2cResponse::ack, 0};
            case Imx1I2cPhase::receive:
                if (state != State::reading) return nack;
                return {Imx1I2cResponse::ack, bytes[cursor++]};
            default: return nack;
        }
    }

    // The contents are part of the state, so the identity only names the part.
    uint32_t stateIdentity() const override { return 0x24c02050; }
    void saveState(StateWriter& a) const override {
        auto copy = *this;
        copy.fields(a);
    }
    bool loadState(StateReader& a, bool commit) override {
        auto next = *this;
        next.fields(a);
        if (!a.complete()) return false;
        if (commit) *this = next;
        return true;
    }

   protected:
    template <class A> void fields(A& a) { a.DoBuffer(bytes.data(), bytes.size()).Do8(cursor).DoEnum(state, 5); }

   private:
    enum class State { idle, address, offset, writing, reading };
    Image bytes;
    uint8_t cursor = 0;
    State state = State::idle;
};

#endif
