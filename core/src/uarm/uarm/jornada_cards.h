#ifndef FROND_JORNADA_CARDS_H
#define FROND_JORNADA_CARDS_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "geofox_modem.h"
#include "machine_state_archive.h"
#include "net/WifiRouter.h"
#include "psion7_card.h"
#include "spitz_cf_ethernet.h"

// One card on the SA11x0 bus. The board drives power, reset and the companion interrupt pins.
class JornadaCardSocket {
   public:
    enum class Type : uint8_t { empty, storage, modem, ethernet };

    Type type() const {
        if (storage.present()) return Type::storage;
        if (modem) return Type::modem;
        if (ethernet) return Type::ethernet;
        return Type::empty;
    }

    bool insert(SdCardStore& store, bool writeProtected) {
        if (type() != Type::empty || !storage.attach(store, writeProtected)) return false;
        storage.setPins(powered, reset);
        return true;
    }

    bool insertModem(void* clock, uint64_t (*now)(void*)) {
        if (type() != Type::empty || !now) return false;
        auto card = std::make_unique<GeofoxModem>(clock, now);
        std::string error;
        if (!card->start(error)) return false;
        card->setPins({powered, reset});
        modem = std::move(card);
        return true;
    }

    bool insertEthernet() {
        if (type() != Type::empty) return false;
        auto card = std::make_unique<Ethernet>();
        if (!card->router.Valid()) return false;
        ethernet = std::move(card);
        return true;
    }

    void eject() {
        storage.detach();
        modem.reset();
        ethernet.reset();
    }

    void setWriteProtected(bool locked) { storage.setWriteProtected(locked); }
    bool writeProtected() const { return storage.present() && storage.writeProtected(); }

    void setPins(bool power, bool heldReset) {
        storage.setPins(power, heldReset);
        if (modem) modem->setPins({power, heldReset});
        if (ethernet && ((powered && !power) || (!reset && heldReset))) ethernet->reset();
        powered = power;
        reset = heldReset;
    }

    bool readyPin() const {
        if (!powered || reset) return false;
        if (storage.present()) return storage.ready() && !storage.interrupt();
        if (modem) return modem->ready() && !modem->interrupt();
        return ethernet && !ethernet->config.ResetAsserted() && !ethernet->interrupt();
    }

    bool access(Sa11x0::CardSpace space, uint32_t offset, unsigned size, bool write, uint32_t& value,
                uint64_t now) {
        if (size != 1 && size != 2 && size != 4) return false;
        if (storage.present()) return storage.access(space, offset, size, write, value);
        if (!write) value = UINT32_MAX;
        if (!powered || reset) return true;

        uint8_t bytes[4];
        std::memcpy(bytes, &value, size);
        const bool attribute = space == Sa11x0::CardSpace::attribute;
        const bool io = space == Sa11x0::CardSpace::io;
        if (modem) modem->accessWindow(attribute, io, offset, size, write, bytes);
        if (ethernet) ethernet->access(attribute, io, offset, size, write, bytes, now);
        if (!write) std::memcpy(&value, bytes, size);
        return true;
    }

    uint64_t nsToEvent(uint64_t now) const {
        uint64_t at = UINT64_MAX;
        if (modem) at = modem->nextEvent();
        if (ethernet && powered && !reset && ethernet->ioEnabled()) at = ethernet->pollAt;
        const uint64_t io = at == UINT64_MAX ? at : at > now ? at - now : 0;
        return std::min(storage.nsToEvent(), io);
    }

    bool advance(uint64_t elapsed, uint64_t now) {
        const bool storageChanged = storage.advance(elapsed);
        if (modem && now >= modem->nextEvent()) {
            modem->service(now);
            return true;
        }
        if (ethernet && powered && !reset && ethernet->ioEnabled() && now >= ethernet->pollAt) {
            ethernet->service(now);
            return true;
        }
        return storageChanged;
    }

    std::string describe() const {
        if (modem) return modem->describe();
        if (ethernet) return "ethernet tx=" + std::to_string(ethernet->sent) +
                             " rx=" + std::to_string(ethernet->received);
        return storage.present() ? "storage" : "off";
    }

    // The reader receives a fresh socket and the media backing selected by the session.
    template <class Archive> bool state(Archive& a, SdCardStore* store, void* clock,
                                        uint64_t (*now)(void*), bool allowSwap = false, bool* removed = nullptr) {
        uint8_t kind = uint8_t(type());
        a.Do8(kind).DoBool(powered).DoBool(reset);
        if (!a.ok()) return false;
        if constexpr (Archive::loading) {
            if (kind == uint8_t(Type::modem) && !insertModem(clock, now)) return false;
            if (kind == uint8_t(Type::ethernet) && !insertEthernet()) return false;
        }
        switch (Type(kind)) {
            case Type::empty:
                return true;
            case Type::storage:
                return store && storage.state(a, *store, allowSwap, removed) && a.ok() &&
                       (storage.present() || (removed && *removed));
            case Type::modem:
                modem->state(a);
                return a.ok();
            case Type::ethernet:
                ethernet->config.SaveLoad(a);
                ethernet->nic.SaveLoad(a);
                a.Do64(ethernet->pollAt);
                return a.ok();
        }
        return false;
    }

   private:
    struct Ethernet {
        frondNet::WifiRouter router;
        SpitzCfEthernet nic;
        CfConfig config;
        uint64_t pollAt = 0;
        uint64_t sent = 0, received = 0;

        bool ioEnabled() const { return config.IoMode() == 1 && !config.ResetAsserted(); }
        bool interrupt() const { return ioEnabled() && nic.Irq(); }

        void reset() {
            config = {};
            nic.Reset();
            pollAt = 0;
            sent = received = 0;
        }

        void access(bool attribute, bool io, uint32_t offset, unsigned size, bool write, uint8_t* data,
                    uint64_t now) {
            if (attribute) {
                for (unsigned i = 0; i < size; ++i) {
                    const auto address = offset + i;
                    if (address < CfConfig::base) {
                        if (!write && !config.ResetAsserted()) data[i] = SpitzCfEthernet::SocketLpeAttribute(address);
                        continue;
                    }
                    const bool before = config.ResetAsserted();
                    const auto byte = config.Attribute(address, write, data[i], true, !before, interrupt());
                    if (!write) data[i] = byte;
                    if (!before && config.ResetAsserted()) nic.Reset();
                }
            } else if (io && ioEnabled() && offset - 0x300u < 32) {
                struct Context {
                    Ethernet& card;
                    uint64_t time;
                } context{*this, now};
                const auto transmit = [](void* opaque, const uint8_t* frame, size_t length) {
                    auto& send = *static_cast<Context*>(opaque);
                    ++send.card.sent;
                    send.card.router.Input(frame, length, send.time);
                };
                const unsigned port = offset - 0x300u;
                // The Socket card mirrors the data and reset registers within separate eight-port windows.
                if (port >= 0x10) nic.Access(port >= 0x18 ? 0x1f : 0x10, write, data, size, transmit, &context);
                else for (unsigned i = 0; i < size && port + i < 0x10; ++i)
                    nic.Access(port + i, write, data + i, 1, transmit, &context);
            }
        }

        void service(uint64_t now) {
            pollAt = now + 1'000'000;
            router.Poll(now);
            std::vector<uint8_t> frame;
            for (unsigned i = 0; i < 64 && router.Receive(frame); ++i)
                if (nic.Receive(frame.data(), frame.size())) ++received;
        }
    };

    Psion7Card storage;
    std::unique_ptr<GeofoxModem> modem;
    std::unique_ptr<Ethernet> ethernet;
    bool powered = false, reset = false;
};

class JornadaCards {
   public:
    static constexpr unsigned socketCount = 2;
    static constexpr unsigned pcCard = 0, compactFlash = 1;
    using Type = JornadaCardSocket::Type;

    void setClock(void* context, uint64_t (*now)(void*)) {
        clock = context;
        time = now;
    }

    void bindStorage(unsigned index, SdCardStore& store) {
        if (index < socketCount) stores[index] = &store;
    }
    void allowCompactFlashSwap(bool allow) { allowCfSwap = allow; }
    bool compactFlashRemovedOnLoad() const { return cfRemoved; }
    bool takeCompactFlashRemoval() { return std::exchange(cfRemoved, false); }

    bool insertStorage(unsigned index, SdCardStore& store, bool locked) {
        if (index >= socketCount || type(index) != Type::empty) return false;
        if (!create(index).insert(store, locked)) return false;
        bindStorage(index, store);
        return true;
    }

    bool insertIo(Type type) {
        if (type == Type::modem) return create(pcCard).insertModem(clock, time);
        if (type == Type::ethernet) return create(pcCard).insertEthernet();
        return false;
    }

    void eject(unsigned index) {
        if (slots && index < socketCount) (*slots)[index].eject();
    }

    JornadaCardSocket* socket(unsigned index) {
        return slots && index < socketCount ? &(*slots)[index] : nullptr;
    }

    const JornadaCardSocket* socket(unsigned index) const {
        return slots && index < socketCount ? &(*slots)[index] : nullptr;
    }

    Type type(unsigned index) const {
        const auto* card = socket(index);
        return card ? card->type() : Type::empty;
    }

    std::string describe(unsigned index) const {
        const auto* card = socket(index);
        return card ? card->describe() : "off";
    }

    bool active() const { return slots && (type(pcCard) != Type::empty || type(compactFlash) != Type::empty); }

    bool access(unsigned index, Sa11x0::CardSpace space, uint32_t offset, unsigned size, bool write,
                uint32_t& value) {
        auto* card = socket(index);
        if (card) return card->access(space, offset, size, write, value, now());
        if (!write) value = UINT32_MAX;
        return true;
    }

    bool advance(uint64_t ns) {
        if (!active()) return false;
        const auto current = now();
        bool changed = false;
        for (auto& slot : *slots) changed |= slot.advance(ns, current);
        return changed;
    }

    uint64_t nsToEvent() const {
        if (!active()) return UINT64_MAX;
        const auto current = now();
        return std::min((*slots)[0].nsToEvent(current), (*slots)[1].nsToEvent(current));
    }

    void save(StateWriter& a) const {
        if (!active()) return;
        for (unsigned i = 0; i < socketCount; ++i) (*slots)[i].state(a, stores[i], clock, time);
    }

    bool load(StateReader& a) {
        if (a.complete()) {
            slots.reset();
            cfRemoved = false;
            return true;
        }
        auto next = std::make_shared<Slots>();
        bool removed = false;
        for (unsigned i = 0; i < socketCount; ++i) {
            const bool swap = i == compactFlash && allowCfSwap;
            if (!(*next)[i].state(a, stores[i], clock, time, swap, swap ? &removed : nullptr)) return false;
        }
        if (!a.complete() || ((*next)[compactFlash].type() != Type::empty &&
                              (*next)[compactFlash].type() != Type::storage)) return false;
        slots = std::move(next);
        cfRemoved = removed;
        return true;
    }

   private:
    using Slots = std::array<JornadaCardSocket, socketCount>;
    std::shared_ptr<Slots> slots;
    std::array<SdCardStore*, socketCount> stores{};
    bool allowCfSwap = false, cfRemoved = false;
    void* clock = nullptr;
    uint64_t (*time)(void*) = nullptr;

    uint64_t now() const { return time ? time(clock) : 0; }

    JornadaCardSocket& create(unsigned index) {
        if (!slots) slots = std::make_shared<Slots>();
        return (*slots)[index];
    }
};

#endif
