#pragma once

#include "EmTRGModemSocket.h"
#include "../../../../uarm/uarm/machine_state_archive.h"
#include "../../../../uarm/uarm/geofox_modem.h"

namespace frondCF {
class Modem final : public Socket {
   public:
    // The runner checks the slot before inserting the card.
    static bool Start(std::string& error) {
        if (active) {
            error = "The CF modem is already running.";
            return false;
        }
        std::unique_ptr<Modem> test(new Modem);
        if (!test->card.start(error, &test->sync)) return false;
        active = test.release();
        return true;
    }
    static frondModem::PipeLine& Sync() { return static_cast<Modem*>(active)->sync; }
    std::vector<uint8_t> Snapshot() override {
        std::vector<uint8_t> bytes;
        StateWriter writer(bytes);
        card.cfState(writer);
        return bytes;
    }
    static bool Restore(const std::vector<uint8_t>& bytes) {
        std::unique_ptr<Modem> next(new Modem);
        StateReader reader(bytes.data(), bytes.size());
        next->card.cfState(reader);
        if (!reader.complete()) return false;
        next->pins = next->card.socketPins();
        next->generation = frondLab::Current().cardGeneration;
        std::string error;
        if (!next->card.start(error, &next->sync)) return false;
        Stop();
        active = next.release();
        return true;
    }
    static bool Active() { return active != nullptr; }
    static void Stop() {
        delete static_cast<Modem*>(active);
        active = nullptr;
    }
    static void Service(uint64_t guestNs) {
        if (auto* test = static_cast<Modem*>(active)) {
            test->now = guestNs;
            test->Refresh();
            if (test->card.ready()) test->card.service(guestNs);
            test->Notify();
        }
    }

   private:
    Modem() : card(this, [](void* p) { return static_cast<Modem*>(p)->now; }) {}
    void Pins(bool power, bool reset) override {
        pins = {power, reset};
        Notify();
    }
    void Refresh() {
        const auto& lab = frondLab::Current();
        if (generation != lab.cardGeneration) {
            generation = lab.cardGeneration;
            card.reset();
        }
        card.setPins({pins.powerEnabled && lab.cardPower && lab.cardOnline, pins.resetAsserted});
    }
    bool Interrupt() override {
        Refresh();
        return frondLab::Current().cardIrq && card.interrupt();
    }
    uint16_t Access(uint32_t offset, unsigned bytes, bool swapped, bool write, uint16_t value) override {
        Refresh();
        if (bytes != 1 && bytes != 2) return 0xffff;
        // CF16550 uses byte ports at 0x800 + the CIS port. Words follow the CF bus swap latch.
        uint8_t data[2]{uint8_t(value), uint8_t(value >> 8)};
        if (bytes == 2 && swapped) std::swap(data[0], data[1]);
        const bool io = offset >= 0x800 && offset < 0x1000;
        card.accessWindow(offset < 0x800, io, io ? offset - 0x800 : offset, bytes, write, data);
        // A reset detached the UART. The driver can send AT in the same slice as COR.
        if (write && offset == 0x200 && card.ready()) card.service(now);
        Notify();
        if (bytes == 1) return data[0];
        if (swapped) std::swap(data[0], data[1]);
        return data[0] | (uint16_t(data[1]) << 8);
    }

    uint64_t now{}, generation{};
    GeofoxPcCard::Pins pins{true, false};
    frondModem::PipeLine sync;
    GeofoxModem card;
};
}
