#pragma once

#include "Dcf660w.h"
#include "net/WifiRouter.h"
#include "soc_SA11x0.h"

#include <cstdint>
#include <vector>

// Lucent Hermes on a StrongARM PC Card socket. The router connects the guest to Frond's access point.
class PsionWaveLan {
   public:
    PsionWaveLan() {
        router.Wireless();
        controller.transmitFrame = [this](const std::vector<uint8_t>& frame) {
            router.Input(frame.data(), frame.size(), accessAt);
        };
        controller.SetNetworkAvailable(router.Valid());
    }

    bool valid() const { return router.Valid(); }
    bool ready() const { return powered && !heldReset && !controller.InReset(); }
    bool interrupt() const { return ready() && controller.IrqAsserted(); }
    bool takeInterruptEdge() {
        const bool level = interrupt();
        const bool raised = level && !lastInterrupt;
        lastInterrupt = level;
        return raised;
    }
    bool associated() const { return ready() && controller.Associated(); }
    uint64_t nextEvent() const { return associated() ? pollAt : UINT64_MAX; }

    void setPins(bool power, bool reset) {
        if ((powered && !power) || (!heldReset && reset)) {
            controller.Reset();
            pollAt = 0;
            lastInterrupt = false;
            readAt = writeAt = noByte;
        }
        powered = power;
        heldReset = reset;
    }

    void service(uint64_t now) {
        pollAt = now + 1'000'000;
        router.Poll(now);
        std::vector<uint8_t> frame;
        for (unsigned i = 0; i < 64 && router.Receive(frame); ++i)
            controller.ReceiveFrame(frame);
    }

    void access(Sa11x0::CardSpace space, uint32_t offset, unsigned size, bool write,
                uint32_t& value, uint64_t now) {
        accessAt = now;
        if (!powered || heldReset) {
            if (!write) value = UINT32_MAX;
            return;
        }
        if (space == Sa11x0::CardSpace::attribute) {
            for (unsigned i = 0; i < size; ++i) {
                if (write) {
                    controller.WriteAttribute(offset + i, uint8_t(value >> (8 * i)));
                    readAt = writeAt = noByte;
                } else {
                    value &= ~(0xffu << (8 * i));
                    value |= uint32_t(controller.ReadAttribute(offset + i)) << (8 * i);
                }
            }
        } else if (space == Sa11x0::CardSpace::io && size == 1 && offset < 64) {
            accessByte(uint8_t(offset), write, value);
        } else if (space == Sa11x0::CardSpace::io && size >= 2 && !(offset & 1) && offset < 64) {
            readAt = writeAt = noByte;
            if (write) controller.WriteIo(offset, uint16_t(value));
            else value = 0xffff0000u | controller.ReadIo(offset);
            if (size == 4 && offset + 2 < 64) {
                if (write) controller.WriteIo(offset + 2, uint16_t(value >> 16));
                else value = uint16_t(value) | (uint32_t(controller.ReadIo(offset + 2)) << 16);
            }
        } else if (!write) value = UINT32_MAX;
    }

    template <class A> void state(A& a) {
        a.DoBool(powered).DoBool(heldReset).DoBool(lastInterrupt).Do64(pollAt)
            .Do8(readAt).Do8(writeAt).Do8(writeLow).Do16(readWord);
        a.Require((readAt == noByte || readAt < 64) &&
                      (writeAt == noByte || (writeAt < 64 && !(writeAt & 1))),
                  "WaveLAN byte latch");
        std::vector<uint8_t> bytes;
        if constexpr (!A::loading) bytes = controller.Save();
        a.DoVector(bytes, Dcf660w::maxSnapshotBytes);
        if constexpr (A::loading) {
            if (a.ok()) a.Require(controller.Load(bytes.data(), bytes.size()), "WaveLAN controller");
        }
    }

   private:
    // The EPOC driver transfers Hermes words with paired low and high byte cycles.
    void accessByte(uint8_t offset, bool write, uint32_t& value) {
        const uint8_t word = offset & ~1u;
        if (write) {
            readAt = noByte;
            if (offset & 1) {
                controller.WriteIo(word, uint16_t((value << 8) | (writeAt == word ? writeLow : 0)));
                writeAt = noByte;
            } else {
                writeLow = uint8_t(value);
                writeAt = word;
            }
        } else {
            if (readAt == offset) {
                readAt = noByte;
            } else {
                readWord = controller.ReadIo(word);
                readAt = offset ^ 1;
            }
            value = uint8_t(readWord >> ((offset & 1) * 8));
        }
    }

    static constexpr uint8_t noByte = 0xff;
    uint8_t readAt = noByte, writeAt = noByte, writeLow = 0;
    uint16_t readWord = 0;
    frondNet::WifiRouter router;
    Dcf660w controller{Dcf660w::Variant::hermes};
    bool powered = false, heldReset = false, lastInterrupt = false;
    uint64_t accessAt = 0, pollAt = 0;
};
