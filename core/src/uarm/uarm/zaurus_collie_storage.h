#pragma once

#include <cstring>

#include "jornada_cards.h"
#include "sa1110_wince_machine.h"
#include "sd_spi_card.h"
#include "zaurus_locomo.h"

namespace zaurus {

class CollieStorage {
   public:
    void bind(LoCoMo& chip, Sa1110WinCeMachine& machine) {
        // Sharp uses the single-block start token for each block of CMD25.
        sd.legacyMultiWriteToken = true;
        chip.setSpiExchange([this, &chip](uint8_t byte) {
            return sd.sectors && sdPowered(chip) ? sd.exchange(byte) : 0xff;
        });
        cards.setClock(&machine, [](void* context) { return static_cast<Sa1110WinCeMachine*>(context)->nanoseconds(); });
        cards.bindStorage(cf, sdCardStore(1));
    }

    void reset(LoCoMo& chip, Sa11x0& soc) {
        sd.reset();
        pins(chip);
        cfPins(soc, 0, 0, 0, false);
    }

    void setSd(bool inserted, LoCoMo& chip) {
        sd.reset();
        sd.id.fill(0);
        sd.sectors = inserted ? sdCardSectorCount() : 0;
        if (sd.sectors) std::strncpy(sd.id.data(), sdCardGetId(), sd.id.size() - 1);
        pins(chip);
    }

    void setSdWriteProtect(bool locked, LoCoMo& chip) {
        sd.writeProtected = locked;
        pins(chip);
    }

    bool sdInserted() const { return sd.sectors != 0; }
    const char* sdIdentity() const { return sd.id.data(); }

    bool sdPowered(const LoCoMo& chip) const { return chip.gpioOutput(sdPower); }

    void spiPinsChanged(const LoCoMo& chip, bool previouslyPowered, bool previouslySelected) {
        if (previouslyPowered && !sdPowered(chip)) sd.reset();
        else if (previouslySelected && !chip.spiSelected()) sd.deselect();
    }

    bool insertCf(bool locked) { return cards.insertStorage(cf, sdCardStore(1), locked); }
    void ejectCf() { cards.eject(cf); }
    bool cfInserted() const { return cards.type(cf) == JornadaCards::Type::storage; }
    void allowCfSwap(bool allowed) { cards.allowCompactFlashSwap(allowed); }

    uint16_t cfStatus(uint16_t power, uint16_t control) const {
        if (!cfInserted()) return 4;
        return 0xb0 | (ready(power, control) ? 2 : 0);
    }

    uint16_t cfPower(uint16_t value) const {
        return value | ((value & 0x80) && (value & 3) ? 0x8040 : 0);
    }

    void cfPins(Sa11x0& soc, uint16_t mode, uint16_t power, uint16_t control, bool edges = true) {
        if (auto* slot = cards.socket(cf)) slot->setPins(power & 3, control & 0x80);
        const bool powered = ready(power, control);
        const bool present = cfInserted();
        const bool io = (mode & 0x10) != 0;
        const auto* slot = cards.socket(cf);
        // The socket pin is READY in memory mode and active-low IREQ in I/O mode.
        const bool readyLevel = io ? !powered || (slot && slot->readyPin()) : powered;
        soc.setGpio(22, !present, edges);
        soc.setGpio(14, !present || readyLevel, edges);
    }

    bool access(unsigned socket, Sa11x0::CardSpace space, uint32_t offset, unsigned width,
                bool write, uint32_t& value) {
        if (socket == 0) return cards.access(cf, space, offset, width, write, value);
        if (!write) value = UINT32_MAX;
        return true;
    }

    bool advance(uint64_t ns) { return cards.advance(ns); }
    uint64_t nsToEvent() const { return cards.nsToEvent(); }

    void save(StateWriter& a) {
        if (!sdInserted() && !cfInserted()) return;
        sd.state(a);
        cards.save(a);
    }

    bool load(StateReader& a) {
        sd.sectors = 0;
        sd.id.fill(0);
        sd.reset();
        if (!a.complete()) {
            sd.state(a);
            if (!a.ok() || !sd.valid()) return false;
        }
        return cards.load(a);
    }

   private:
    static constexpr unsigned cf = JornadaCards::compactFlash;
    static constexpr unsigned sdDetect = 13, sdProtect = 14, sdPower = 15;
    SdSpiCard sd;
    JornadaCards cards;

    bool ready(uint16_t power, uint16_t control) const {
        return cfInserted() && (power & 3) && !(control & 0x80);
    }

    void pins(LoCoMo& chip) const {
        chip.setGpioInput(sdDetect, !sdInserted());
        chip.setGpioInput(sdProtect, sd.writeProtected);
    }
};

}  // namespace zaurus
