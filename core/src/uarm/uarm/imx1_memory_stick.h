#ifndef FROND_IMX1_MEMORY_STICK_H
#define FROND_IMX1_MEMORY_STICK_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

#include "imx1_clie_board.h"
#include "MemoryStickCard.h"
#include "MemoryStickProCard.h"
#include "machine_state_archive.h"

// The i.MX1's Memory Stick host controller at 0x0021a000 (chapter 23), with its stick. A command takes no time: a
// read's bytes are there at once, and a write is done with its last word. The controller's own interrupt isn't raised,
// as Sony's driver polls. The machine has a pointer to it, the board owns it.
class Imx1MemoryStick final : public Imx1MemoryStickPort {
   public:
    static constexpr uint32_t stateVersion = 1;

    MemoryStickCard* classic() const { return card.get(); }
    MemoryStickProCard* pro() const { return proCard.get(); }
    bool attached() const { return card || proCard; }
    bool inserted() const { return in; }

    void attach(std::unique_ptr<MemoryStickCard>&& stick, bool insert) {
        detach();
        card = std::move(stick);
        card->Reset();
        in = insert;
    }
    void attach(MsProStore&& store, bool insert, bool protect) {
        detach();
        proCard = std::make_unique<MemoryStickProCard>();
        proCard->Attach(std::move(store), protect);
        in = insert;
    }
    void detach() {
        setInserted(false);
        card.reset();
        if (proCard) {
            auto release = std::move(proCard->store.release);
            proCard.reset();
            if (release) release();
        }
    }
    // False with no stick, or one that is there already.
    bool setInserted(bool insert) {
        if (!attached() || in == insert) return false;
        in = insert;
        endTransfer();
        resetCard();
        return true;
    }
    // The controller and the card's own registers as at power on. The stick stays.
    void reset() {
        registers = {};
        registers[control] = 0x0500;
        endTransfer();
        resetCard();
    }

    void access(uint32_t offset, bool write, uint32_t& value) override {
        const unsigned index = offset / 2;
        if (!write) {
            value = index == fifo ? pop() : index == control ? registers[control] | status() :
                    index == interrupts ? registers[interrupts] | done : registers[index];
            return;
        }
        switch (index) {
            case command: start(uint16_t(value)); break;
            case fifo: push(uint16_t(value)); break;
            case control:
                // The reset bit is taken as clearing itself.
                if (value & 0x8000) endTransfer();
                registers[control] = value & 0x7f00;
                break;
            case interrupts: registers[interrupts] = value & 0xe000; break;
            default: registers[index] = uint16_t(value);
        }
    }

    uint32_t dmaBytes(bool toStick) const override {
        return (registers[dma] & 0x8000) && toStick == sending() ? length - at : 0;
    }
    uint16_t pop() override {
        if (sending() || at >= length) return 0;
        uint16_t value = buffer[at];
        if (at + 1 < length) value |= uint16_t(buffer[at + 1] << 8);
        at = std::min(at + 2, length);
        if (at == length) {
            if (proCard) proCard->FinishRead(tpc());
            else card->FinishRead(tpc());
            finish(true);
        }
        return value;
    }
    void push(uint16_t value) override {
        if (!sending() || at >= length) return;
        buffer[at] = uint8_t(value);
        if (at + 1 < length) buffer[at + 1] = uint8_t(value >> 8);
        at = std::min(at + 2, length);
        if (at < length) return;
        // A plain classic page write raises no card interrupt, one that a write command waits for does.
        const bool waited = card && (card->state.operation == 3 || card->state.operation == 4);
        const bool ok = proCard ? proCard->TpcWrite(tpc(), buffer.data(), length) : card->TpcWrite(tpc(), buffer.data(), length);
        finish(ok, waited);
    }

    // Whether a stick is part of the state, so a load can tell the machine has the same one.
    uint32_t stateIdentity() const { return proCard ? 2 : card ? 1 : 0; }
    void saveState(StateWriter& a) const {
        auto r = registers;
        auto d = done;
        auto b = buffer;
        auto w = std::pair{length, at};
        bool present = in;
        uint32_t kind = stateIdentity();
        a.DoBuffer16(r.data(), r.size()).Do16(d).DoBuffer(b.data(), b.size()).Do32(w.first).Do32(w.second).DoBool(present).Do32(kind);
        if (kind == 1) {
            uint32_t megabytes = card->media.Shape().megabytes;
            bool protect = card->media.WriteProtected();
            auto state = card->state;
            a.Do32(megabytes).DoBool(protect);
            cardFields(a, state);
        } else if (kind == 2) {
            uint32_t sectors = proCard->Sectors();
            bool protect = proCard->writeProtected;
            auto state = proCard->state;
            a.Do32(sectors).DoBool(protect);
            cardFields(a, state);
        }
    }
    // The next load takes a state of another stick: this one stays, out of the slot, and nothing is under way.
    void swapOnLoad(bool swap) { swapping = swap; }
    bool loadState(StateReader& a, bool commit) {
        decltype(registers) r{};
        uint16_t d = 0;
        decltype(buffer) b{};
        uint32_t count = 0, position = 0, kind = 0, size = 0;
        bool present = false, protect = false;
        a.DoBuffer16(r.data(), r.size()).Do16(d).DoBuffer(b.data(), b.size()).Do32(count).Do32(position).DoBool(present).Do32(kind);
        if (!a.complete() && !kind) return false;
        if (count > b.size() || position > count || kind > 2 || (present && !kind)) return false;
        // Waiting bytes belong to a stick.
        if (!kind && position < count) return false;
        MemoryStickCard::State classicState;
        MemoryStickProCard::State proState;
        if (kind) {
            a.Do32(size).DoBool(protect);
            if (kind == 1) cardFields(a, classicState);
            else cardFields(a, proState);
            if (!a.complete()) return false;
        }
        if (!swapping) {
            if (kind != stateIdentity()) return false;
            if (kind == 1 && (card->media.Shape().megabytes != size || !MemoryStickCard::Valid(classicState, card->media.Shape())))
                return false;
            if (kind == 2 && (proCard->Sectors() != size || !MemoryStickProCard::Valid(proState, size, proCard->AttributeSectors())))
                return false;
        }
        if (!commit) return true;
        registers = r;
        if (swapping) {
            swapping = false;
            in = false;
            endTransfer();
            resetCard();
            return true;
        }
        done = d;
        buffer = b;
        length = count;
        at = position;
        in = present;
        if (kind == 1) {
            card->state = classicState;
            card->media.SetWriteProtected(protect);
        } else if (kind == 2) {
            proCard->state = proState;
            proCard->writeProtected = protect;
        }
        return true;
    }

   private:
    enum Register : unsigned { command = 0, control = 1, fifo = 2, interrupts = 3, dma = 9, registerCount = 10 };
    enum Done : uint16_t { ready = 0x80, stickInterrupt = 0x40, badCheck = 2, timeout = 1 };

    uint8_t tpc() const { return uint8_t(registers[command] >> 12); }
    bool sending() const { return registers[command] & 0x8000; }
    void endTransfer() {
        registers[command] = 0;
        length = at = 0;
        done = 0;
    }
    void resetCard() {
        if (card) card->Reset();
        if (proCard) proCard->Reset();
    }
    // The stick's interrupt line, a data request, and the FIFO's empty and full bits. Its transmit side is never full.
    uint32_t status() const {
        const uint32_t left = length - at;
        const bool reading = !sending();
        return ((done & stickInterrupt) ? 0x80 : 0) | (left ? 0x40 : 0) | (reading && left ? 0 : 8) |
               (reading && left >= 8 ? 4 : 0) | 2;
    }
    void start(uint16_t value) {
        endTransfer();
        registers[command] = value;
        if (!in) {
            done = ready | timeout;
            return;
        }
        length = (value & 0x3ff) ? value & 0x3ff : 1024;
        buffer.fill(0);
        if (sending()) return;
        const bool ok = proCard ? proCard->TpcRead(tpc(), buffer.data(), length) : card->TpcRead(tpc(), buffer.data(), length);
        if (ok) return;
        length = 0;
        done = ready | timeout;
    }
    void finish(bool ok, bool waited = false) {
        const auto id = tpc();
        done = ready | (ok ? 0 : timeout);
        const bool event = proCard ? MemoryStickProCard::Event(id) : id == 0xe || id == 2 || (id == 0xd && waited);
        if (ok && event) done |= stickInterrupt;
    }
    template <class A, class S> static void cardFields(A& a, S& s) {
        a.DoBuffer(s.reg.data(), s.reg.size()).DoBuffer(s.page.data(), s.page.size());
        a.Do32(s.readStart).Do32(s.readSize).Do32(s.writeStart).Do32(s.writeSize).Do32(s.operation);
        if constexpr (std::is_same_v<S, MemoryStickCard::State>) a.Do32(s.bufferFlags);
        else a.Do32(s.address).Do32(s.remaining).Do32(s.open).Do32(s.loaded);
    }

    std::unique_ptr<MemoryStickCard> card;
    std::unique_ptr<MemoryStickProCard> proCard;
    bool in = false, swapping = false;
    std::array<uint16_t, registerCount> registers{0, 0x0500};
    uint16_t done = 0;
    std::array<uint8_t, 1024> buffer{};
    uint32_t length = 0, at = 0;
};

#endif
