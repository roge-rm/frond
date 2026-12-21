#ifndef FROND_NEWTON_PCCARD_H
#define FROND_NEWTON_PCCARD_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "geofox_modem.h"
#include "net/WifiRouter.h"
#include "newton_card.h"
#include "spitz_cf_ethernet.h"

// The Runt maps attribute and common memory as separate chip selects.
class NewtonPcCard {
  public:
    using Type = newtonCard::Media;
    static constexpr uint32_t attributeBase = 0x10000000, commonBase = 0x14000000;
    static constexpr uint32_t windowSize = 0x04000000;
    static constexpr size_t maxBytes = newtonCard::maxBytes;

    static bool validSize(Type media, size_t size) {
        switch (media) {
            case Type::none: case Type::modem: case Type::ethernet: return size == 0;
            case Type::sram: case Type::flash5v: return size == (1u << 20);
            case Type::flash: return size == (2u << 20) || size == maxBytes;
        }
        return false;
    }

    bool insert(Type media, std::vector<uint8_t> image, bool locked) {
        if (present() || media == Type::none || !validSize(media, image.size())) return false;
        std::unique_ptr<ModemCard> nextModem;
        std::unique_ptr<EthernetCard> nextEthernet;
        if (media == Type::modem) {
            nextModem = std::make_unique<ModemCard>();
            std::string error;
            if (!nextModem->device.start(error)) return false;
        } else if (media == Type::ethernet) {
            nextEthernet = std::make_unique<EthernetCard>();
            if (!nextEthernet->router.Valid()) return false;
        }

        type = media;
        bytes = std::move(image);
        writeProtected = locked;
        inserted = true;
        reset();
        modem = std::move(nextModem);
        ethernet = std::move(nextEthernet);
        return true;
    }

    void eject() { inserted = false; reset(); modem.reset(); ethernet.reset(); }
    bool reinsert() {
        if (inserted || type == Type::none) return false;
        return insert(type, std::move(bytes), writeProtected);
    }
    bool present() const { return inserted; }
    bool locked() const { return writeProtected; }
    bool setLocked(bool locked) {
        if (present() || !newtonCard::storage(type)) return false;
        writeProtected = locked;
        return true;
    }
    Type media() const { return type; }
    const std::vector<uint8_t>& image() const { return bytes; }
    void advance(uint64_t clocks, bool powered, bool resetAsserted) {
        if (ethernet) {
            if (!powered || resetAsserted) {
                if (ethernet->powered) ethernet->device.Reset();
                ethernet->powered = false;
                ethernet->config = 0;
                return;
            }
            ethernet->powered = true;
            ethernet->time = clocks * nanosecondsPerClock;
            if (clocks >= ethernet->nextPoll) {
                ethernet->nextPoll = clocks + 1'000'000 / nanosecondsPerClock;
                ethernet->router.Poll(ethernet->time);
                for (unsigned i = 0; i < 64 && ethernet->router.Receive(ethernet->frame); ++i)
                    if (ethernet->config & 0x3f)
                        ethernet->device.Receive(ethernet->frame.data(), ethernet->frame.size());
            }
        }
        if (!modem) return;
        modem->time = clocks * nanosecondsPerClock;
        modem->device.setPins({powered, resetAsserted});
        if (modem->device.nextEvent() <= modem->time) modem->device.service(modem->time);
    }
    uint64_t nextEventClock() const {
        if (ethernet && ethernet->powered) return ethernet->nextPoll;
        const auto next = modem ? modem->device.nextEvent() : UINT64_MAX;
        return next == UINT64_MAX ? next : next / nanosecondsPerClock + (next % nanosecondsPerClock != 0);
    }
    bool irq() const {
        return (modem && modem->device.interrupt()) ||
               (ethernet && (ethernet->config & 0x3f) && ethernet->device.Irq());
    }
    std::string modemStatus() const { return modem ? modem->device.describe() : "off"; }
    uint32_t status(bool powered) const {
        if (!present()) return 0;
        return 0x1a | ((modem ? modem->device.ready() : powered) ? 4 : 0) | (writeProtected ? 0x20 : 0);
    }
    void reset() {
        for (auto& chip : flash) chip = {};
        flashControl = flashSleep = flashMask = flashReadyMode = flashPower = 0;
        if (modem) modem->device.reset();
        if (ethernet) {
            ethernet->config = 0;
            ethernet->powered = false;
            ethernet->nextPoll = 0;
            ethernet->device.Reset();
        }
    }

    bool access(uint32_t pa, unsigned size, bool write, uint8_t* data, bool powered, bool vpp,
                bool secondWord = false);
    template <class A> void state(A& a) {
        auto value = uint8_t(type);
        a.Do8(value).DoBool(inserted).DoBool(writeProtected).Do8(flashControl);
        a.Do8(flashSleep).Do8(flashMask).Do8(flashReadyMode).Do8(flashPower);
        a.Require(flashControl <= 3 && flashReadyMode <= 3 && !(flashPower & ~4), "Newton flash card control");
        a.DoVector(bytes, maxBytes);
        if constexpr (A::loading) type = Type(value);
        a.Require(validSize(type, bytes.size()) && (!inserted || type != Type::none), "Newton PC Card image");
        if (type == Type::modem && inserted) {
            if constexpr (A::loading) modem = std::make_unique<ModemCard>();
            if (modem) modem->device.state(a);
            if constexpr (A::loading) {
                std::string error;
                a.Require(modem->device.start(error), "Newton PC Card modem");
            }
        }
        if (type == Type::ethernet && inserted) {
            if constexpr (A::loading) ethernet = std::make_unique<EthernetCard>();
            a.Require(ethernet && ethernet->router.Valid(), "Newton PC Card Ethernet");
            a.Do8(ethernet->config).Require(!(ethernet->config & 0x80), "Newton Ethernet configuration");
            ethernet->device.SaveLoad(a);
        }
        for (auto& chip : flash) {
            a.Do8(chip.mode).Do8(chip.status);
            a.Require(chip.mode <= (type == Type::flash5v ? uint8_t(amdEraseConfirm) : uint8_t(modeErase)),
                      "Newton PC Card flash command");
        }
    }

  private:
    static constexpr uint64_t nanosecondsPerClock = 1'000'000'000 / 20'000'000;
    struct EthernetCard {
        SpitzCfEthernet device;
        frondNet::WifiRouter router;
        std::vector<uint8_t> frame;
        uint64_t time = 0, nextPoll = 0;
        uint8_t config = 0;
        bool powered = false;
    };
    struct ModemCard {
        uint64_t time = 0;
        GeofoxModem device{&time, [](void* context) { return *static_cast<uint64_t*>(context); }};
    };

    enum : uint8_t { modeArray, modeId, modeStatus, modeProgram, modeErase };
    enum : uint8_t { amdArray, amdUnlock2, amdUnlocked, amdId, amdProgram, amdEraseUnlock1,
                     amdEraseUnlock2, amdEraseConfirm };
    struct FlashChip {
        uint8_t mode = modeArray, status = 0x80;
    };
    uint8_t attribute(uint32_t offset, bool write, uint8_t value);
    uint8_t flashAccess(uint32_t offset, bool write, uint8_t value, bool vpp);
    uint8_t flash5vAccess(uint32_t offset, bool write, uint8_t value);

    Type type = Type::none;
    bool inserted = false, writeProtected = false;
    std::vector<uint8_t> bytes;
    std::array<FlashChip, 4> flash{};
    uint8_t flashControl = 0, flashSleep = 0, flashMask = 0, flashReadyMode = 0, flashPower = 0;
    std::unique_ptr<ModemCard> modem;
    std::unique_ptr<EthernetCard> ethernet;
};

inline uint8_t NewtonPcCard::attribute(uint32_t offset, bool write, uint8_t value) {
    if (type == Type::flash) {
        if (offset == 0x4000) {
            if (write && (value & 0x80)) reset();
            return 0;
        }
        if (offset == 0x4002) {
            if (write) flashPower = value & 4;
            return flashPower;
        }
        if (offset == 0x4100)
            return uint8_t(1 | (writeProtected ? 2 : 0) | ((flashControl & 1) << 2) | ((flashControl & 2) << 3) | (flashPower << 1));
        if (offset == 0x4104) {
            if (write) flashControl = value & 3;
            return flashControl;
        }
        if (offset == 0x4118) {
            if (write) flashSleep = value & (bytes.size() == (2u << 20) ? 1 : 3);
            return flashSleep;
        }
        if (offset == 0x4120) {
            const uint8_t fitted = bytes.size() == (2u << 20) ? 3 : 0xf;
            if (write) flashMask = value & fitted;
            return flashMask | uint8_t(~fitted);
        }
        if (offset == 0x4140) {
            if (write) flashReadyMode = value & 3;
            return flashReadyMode;
        }
    }
    if (write || (offset & 1)) return 0xff;
    const bool sram = type == Type::sram;
    // The Series 2 version string declares the Intel control register base.
    const uint8_t tuple[] = {0x01, 3, 0x62, 0x0d, 0xff, 0x21, 2, 1, 0, 0x14, 0, 0xff};
    const auto capacity = uint8_t(bytes.size() == (2u << 20) ? 0x06 : 0x0e);
    const uint8_t flashTuple[] = {0x01, 3, 0x52, capacity, 0xff,
                                  0x1e, 6, 2, 0x11, 1, 1, 3, 1, 0x18, 2, 0x89, 0xa2,
                                  0x15, 37, 4, 1, 'i','n','t','e','l',0,
                                  'S','E','R','I','E','S','2','-','0',uint8_t((bytes.size() >> 20) + '0'),0,
                                  '2','H',' ','R','E','G','B','A','S','E',' ','4','0','0','0','h',0,0xff,
                                  0x1a, 5, 1, 0, 0, 0x40, 3, 0x14, 0, 0xff};
    const auto index = offset / 2;
    if (sram) return index < sizeof(tuple) ? tuple[index] : 0xff;
    if (type == Type::flash5v) {
        // 5 V-only 1 MiB card with a pair of Am29F040 devices.
        constexpr uint8_t cis[] = {
            0x01, 3, 0x53, 0x0d, 0xff, 0x18, 2, 0x01, 0xa4, 0x17, 3, 0x42, 1, 0xff,
            0x1e, 6, 2, 0x11, 1, 1, 1, 1, 0x21, 2, 1, 0, 0x14, 0, 0xff,
        };
        return index < sizeof(cis) ? cis[index] : 0xff;
    }
    return index < sizeof(flashTuple) ? flashTuple[index] : 0xff;
}

inline uint8_t NewtonPcCard::flashAccess(uint32_t offset, bool write, uint8_t value, bool vpp) {
    const auto lane = offset & 1;
    const auto pair = offset >> 21;
    if (flashPower || (flashSleep & (1u << pair))) return 0xff;
    auto& chip = flash[2 * pair + lane];
    if (!write) {
        if (chip.mode == modeId) return (offset & 2) ? 0xa2 : 0x89;
        if (chip.mode == modeStatus) return chip.status;
        return bytes[offset];
    }
    const bool writable = vpp && !writeProtected && !(flashControl & (offset < (128u << 10) ? 1 : 2));
    if (chip.mode == modeProgram) {
        chip.mode = modeStatus;
        chip.status = writable ? 0x80 : 0x98;
        if (writable) bytes[offset] &= value;
        return 0xff;
    }
    if (chip.mode == modeErase) {
        chip.mode = modeStatus;
        chip.status = value == 0xd0 && writable ? 0x80 : 0xa8;
        if (chip.status == 0x80) {
            constexpr uint32_t block = 128u << 10;
            const auto start = offset & ~(block - 1);
            for (uint32_t i = start + lane; i < start + block; i += 2) bytes[i] = 0xff;
        }
        return 0xff;
    }
    switch (value) {
        case 0xff: chip.mode = modeArray; break;
        case 0x90: chip.mode = modeId; break;
        case 0x70: chip.mode = modeStatus; break;
        case 0x50: chip.status = 0x80; break;
        case 0x40: case 0x10: chip.mode = modeProgram; break;
        case 0x20: chip.mode = modeErase; break;
        default: break;
    }
    return 0xff;
}

inline uint8_t NewtonPcCard::flash5vAccess(uint32_t offset, bool write, uint8_t value) {
    auto& phase = flash[offset & 1].mode;
    // Bradley presents the physical byte address on command cycles.
    const auto address = ((offset ^ 3u) >> 1) & 0x7fff;
    constexpr uint32_t first = 0x5555, second = 0x2aaa, sector = 128u << 10;
    if (!write) {
        const auto idAddress = (offset >> 1) & 0xff;
        if (phase == amdId && idAddress < 3) {
            constexpr uint8_t id[] = {0x01, 0xa4, 0};
            return id[idAddress];
        }
        return bytes[offset];
    }
    if (phase == amdProgram) {
        if (!writeProtected) bytes[offset] &= value;
        phase = amdArray;
        return 0xff;
    }
    if (value == 0xf0) phase = amdArray;
    else switch (phase) {
        case amdArray:
        case amdId:
            if (address == first && value == 0xaa) phase = amdUnlock2;
            break;
        case amdUnlock2:
            phase = address == second && value == 0x55 ? amdUnlocked : amdArray;
            break;
        case amdUnlocked:
            phase = amdArray;
            if (address == first) {
                if (value == 0x90) phase = amdId;
                else if (value == 0xa0) phase = amdProgram;
                else if (value == 0x80) phase = amdEraseUnlock1;
            }
            break;
        case amdEraseUnlock1:
            phase = address == first && value == 0xaa ? amdEraseUnlock2 : amdArray;
            break;
        case amdEraseUnlock2:
            phase = address == second && value == 0x55 ? amdEraseConfirm : amdArray;
            break;
        case amdEraseConfirm: {
            if (!writeProtected && (value == 0x30 || (value == 0x10 && address == first))) {
                const auto start = value == 0x30 ? offset & ~(sector - 1) : 0u;
                const size_t length = value == 0x30 ? sector : bytes.size();
                for (size_t i = start + (offset & 1); i < start + length; i += 2) bytes[i] = 0xff;
            }
            phase = amdArray;
            break;
        }
    }
    return 0xff;
}

inline bool NewtonPcCard::access(uint32_t pa, unsigned size, bool write, uint8_t* data,
                                 bool powered, bool vpp, bool secondWord) {
    if (pa < attributeBase || pa >= commonBase + 2 * windowSize ||
        (size != 1 && size != 2 && size != 4) || pa % size) return false;
    if (!write) std::fill_n(data, size, 0xff);
    if (!present() || !powered) return true;
    if (modem) {
        const bool attributeSpace = pa < commonBase;
        const bool ioSpace = pa >= commonBase + windowSize;
        return modem->device.accessWindow(attributeSpace, ioSpace, (pa - attributeBase) % windowSize,
                                           size, write, data);
    }
    if (ethernet) {
        if (pa < commonBase) {
            constexpr uint8_t cis[] = {
                1, 2, 0, 0xff,
                0x15, 33, 4, 1, 'F','r','o','n','d',0, 'E','t','h','e','r','n','e','t',' ','E','A',' ','L','a','n',' ',
                'A','d','a','p','t','e','r',0,0xff,
                0x21, 2, 6, 0,
                0x1a, 5, 1, 1, 0, 2, 1,
                0x1b, 11, 0xc1, 1, 0x18, 0xe5, 0x60, 0x00, 0x03, 0x1f, 0x30, 0xff, 0xff,
                0x14, 0, 0xff,
            };
            for (unsigned i = 0; i < size; ++i) {
                const auto offset = pa + i - attributeBase;
                if (offset == 0x200) {
                    if (write) {
                        ethernet->config = data[i] & 0x7f;
                        if (data[i] & 0x80) ethernet->device.Reset();
                    } else data[i] = ethernet->config;
                } else if (!write && !(offset & 1) && offset / 2 < sizeof(cis)) {
                    data[i] = cis[offset / 2];
                }
            }
        } else if (pa >= commonBase + windowSize && (ethernet->config & 0x3f)) {
            const auto port = pa - commonBase - windowSize;
            const auto transmit = [](void* context, const uint8_t* frame, size_t count) {
                auto& card = *static_cast<EthernetCard*>(context);
                card.router.Input(frame, count, card.time);
            };
            if ((port == 0x310 || port == 0x312) && size == 4) {
                // The first card cycle occupies the upper half of the BE-32 CPU word.
                const unsigned laneMask = ethernet->device.WordAccess() ? 2 : 3;
                std::array<uint8_t, 4> lanes{};
                if (write)
                    for (unsigned i = 0; i < size; ++i) lanes[i] = data[i ^ laneMask];
                ethernet->device.Access(0x10, write, lanes.data(), size, transmit, ethernet.get());
                if (!write)
                    for (unsigned i = 0; i < size; ++i) data[i] = lanes[i ^ laneMask];
            } else if (port == 0x310 || port == 0x312 || port == 0x31f) {
                ethernet->device.Access(port == 0x31f ? 0x1f : 0x10, write, data, size, transmit, ethernet.get());
            } else if (port >= 0x300 && port < 0x310) {
                ethernet->device.Access(port - 0x300, write, data, size, transmit, ethernet.get());
            }
        }
        return true;
    }
    if (pa >= commonBase + windowSize) return true;
    if (pa < commonBase) {
        for (unsigned i = 0; i < size; ++i) {
            const auto result = attribute(pa + i - attributeBase, write, write ? data[i] : 0);
            if (!write) data[i] = result;
        }
    } else {
        // Runt takes a flash write word's high half as one 16-bit bus cycle.
        const bool flashCycle = type == Type::flash || type == Type::flash5v;
        const auto firstLane = flashCycle && write && size == 4 ? 2u : 0u;
        for (unsigned i = firstLane; i < size; ++i) {
            // Card memory is in guest byte order. ARM610 has already selected the host byte lane.
            const auto offset = ((pa + i - commonBase) ^ (secondWord ? 1u : 3u)) % bytes.size();
            if (type == Type::flash) {
                const auto result = flashAccess(offset, write, write ? data[i] : 0, vpp);
                if (!write) data[i] = result;
            } else if (type == Type::flash5v) {
                const auto result = flash5vAccess(offset, write, write ? data[i] : 0);
                if (!write) data[i] = result;
            } else if (!write) {
                data[i] = bytes[offset];
            } else if (!writeProtected) {
                bytes[offset] = data[i];
            }
        }
    }
    return true;
}

#endif
