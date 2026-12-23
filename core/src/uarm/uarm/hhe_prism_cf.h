#ifndef FROND_HHE_PRISM_CF_H
#define FROND_HHE_PRISM_CF_H

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <utility>
#include <vector>

#include "Dcf660w.h"
#include "hhe_wifi_cf.h"

class HhePrismCf final : public HheWifiCf {
   public:
    // palm is the Tungsten C card: its flash holds the board record (PDA) that the driver reads through AUX.
    // wl110 is Sony's PEGA-WL110, a CF card with the option register at 0x3e0.
    enum class Board { sychip, palm, wl110 };
    explicit HhePrismCf(Board board = Board::sychip) : board(board) {}

    static constexpr std::array<uint8_t, 6> mac{0x02, 0x46, 0x52, 0, 0, 1};

    void setTxSink(TxSink sink) override { prism.transmitFrame = std::move(sink); }
    void setNetworkAvailable(bool on) override { prism.SetNetworkAvailable(on); }
    void setPowered(bool on) override;
    void reset() override;
    bool advance(uint64_t elapsedNs) override { return powered && prism.Advance(elapsedNs); }
    uint64_t idleAdvanceLimitNs() const override { return powered ? prism.IdleAdvanceLimitNs() : UINT64_MAX; }
    bool linkUp() const override { return powered && prism.Associated(); }
    bool irq() const override { return powered && prism.IrqAsserted(); }

    bool attribute(uint32_t offset, unsigned width, bool write, uint32_t& value) override;
    bool access(uint32_t offset, unsigned width, bool write, uint32_t& value) override;
    bool receive(const Frame& ethernet) override { return powered && prism.ReceiveFrame(ethernet); }

    std::vector<uint8_t> save() override;
    bool load(const uint8_t* bytes, size_t size) override;

   private:
    static constexpr unsigned auxPageWords = 64;
    static constexpr unsigned auxPageLimit = 2048;

    uint16_t read(uint32_t offset);
    void write(uint32_t offset, uint16_t value);
    uint16_t transferAux(bool write, uint16_t value);

    Board board;
    Dcf660w prism{board == Board::sychip ? Dcf660w::Variant::sychip : Dcf660w::Variant::palm};
    bool powered = false;
    bool auxEnabled = false;
    bool bootstrap = true;
    uint8_t hcr = 0;
    uint16_t auxPage = 0;
    uint16_t auxOffset = 0;
    std::array<uint16_t, 3> params{};
    std::map<uint32_t, std::array<uint16_t, auxPageWords>> aux;
};

#endif
