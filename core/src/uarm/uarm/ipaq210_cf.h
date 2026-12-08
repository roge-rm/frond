#ifndef FROND_IPAQ210_CF_H
#define FROND_IPAQ210_CF_H

#include <cstddef>
#include <cstdint>
#include <optional>

#include "cf_ata.h"
#include "spitz_cf_ethernet.h"

struct ArmMem;
class Pxa3xxRegisters;

namespace ipaq210Boot {
// The QuickLogic chip's CompactFlash socket, as pcc_quicklogic.dll drives it: a status and control
// block at 0x02000000, then the card's I/O, attribute and common memory windows at 0x02800000,
// 0x03000000 and 0x03800000. Card detect is GPIO101 and GPIO70, both active low.
class CfSocket {
public:
    enum class Card : uint8_t { none, storage, socketLpe, ethernet };
    using Transmit = SpitzCfEthernet::Transmit;

    static constexpr uint32_t base = 0x02000000, size = 0x02000000;
    static constexpr unsigned detectPins[] = {101, 70};

    bool Attach(ArmMem* memory, Pxa3xxRegisters& registers);
    // The bus supplies the sector store; the socket takes its pin callback.
    bool InsertStorage(CfAta::Bus bus);
    bool InsertEthernet(Card kind);
    void Eject();
    Card Inserted() const { return card; }
    void SetWritable(bool writable);
    void SetTransmit(Transmit transmit, void* context) { this->transmit = transmit; transmitContext = context; }
    bool Receive(const uint8_t* frame, size_t size);
    // Machine reset: the socket powers down and the card loses its configuration.
    void Reset();
    // Puts the loaded card back after a state load. Storage needs its bus again; without one the
    // socket comes back empty.
    void Restore(const CfAta::Bus* bus);
    void UpdatePins();
    // The card's IREQ as the QuickLogic interrupt status sees it, in I/O mode only.
    bool CardIrq() const;
    using IrqChanged = void (*)(void* context);
    void SetIrqChanged(IrqChanged changed, void* context) { irqChanged = changed; irqContext = context; }

    template <typename T> void SaveLoad(T& state) {
        uint8_t kind = uint8_t(card);
        state.Do16(control).Do16(events).Do16(spare).Do8(kind);
        config.SaveLoad(state);
        ata.SaveLoad(state);
        if (kind == uint8_t(Card::socketLpe) || kind == uint8_t(Card::ethernet)) {
            if (!ethernet) ethernet.emplace();
            ethernet->SaveLoad(state);
        } else {
            ethernet.reset();
        }
        savedCard = kind <= uint8_t(Card::ethernet) ? Card(kind) : Card::none;
    }
    // The card a loaded state had in the socket.
    Card SavedCard() const { return savedCard; }
    // A loaded ATA state whose sector buffer position and transfer fit a card of `sectors`.
    bool ValidAta(uint32_t sectors) const { return ata.ValidTransfer(sectors); }
    void ForgetSavedCard() { savedCard = Card::none; }

private:
    static bool RegisterAccess(void* context, uint32_t address, uint_fast8_t size, bool write, void* buffer);
    static bool CardAccess(void* context, uint32_t address, uint_fast8_t size, bool write, void* buffer);

    bool Present() const { return card != Card::none; }
    bool Powered() const { return Present() && (control & powerBit); }
    bool Ready() const { return Powered() && !(control & resetBit) && !config.ResetAsserted(); }
    uint16_t Status() const;
    void ResetCard();
    uint8_t Attribute(uint32_t offset, bool write, uint8_t value);
    void Io(uint32_t offset, unsigned size, bool write, uint8_t* bytes);
    void Common(uint32_t offset, unsigned size, bool write, uint8_t* bytes);
    CfAta::Bus AtaBus();

    static constexpr uint16_t powerBit = 1u << 12, resetBit = 1u << 13;

    Pxa3xxRegisters* registers = nullptr;
    Card card = Card::none, savedCard = Card::none;
    uint16_t control = 0, events = 0, spare = 0;
    CfConfig config{};
    CfAta ata{};
    CfAta::Bus backing{};
    std::optional<SpitzCfEthernet> ethernet;
    Transmit transmit = nullptr;
    void* transmitContext = nullptr;
    IrqChanged irqChanged = nullptr;
    void* irqContext = nullptr;
};
}

#endif
