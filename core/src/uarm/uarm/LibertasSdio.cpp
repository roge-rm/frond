#include "LibertasSdio.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <vector>

#include "LibertasFirmware.h"
#include "NetworkSimulation.h"
#include "net/WifiRouter.h"

namespace {
constexpr uint32_t commonCisAddress = 0x1000;
constexpr uint32_t functionCisAddress = 0x1100;
constexpr uint32_t ioPort = 0x10000;
constexpr uint8_t upload = 1, download = 2;
constexpr uint16_t packetData = 0, packetCommand = 1, packetEvent = 3;
constexpr size_t maxPacket = 4096;
constexpr size_t maxQueued = 32;
constexpr size_t maxDataQueued = maxQueued - 2;  // Leave a command reply and a link event.
// Lengths sent by the stock SD8686 B0 driver, excluding the SDIO padding.
constexpr uint32_t helperLength = 0x854;
constexpr uint32_t firmwareLength = 0x1dd0c;
constexpr uint16_t firstFirmwareChunk = 16;
constexpr uint16_t firmwareChunk = 512;

// SDIO 1.10 device identity, 512-byte maximum function block.
constexpr uint8_t commonCis[] = {
    0x20, 4, 0xdf, 0x02, 0x03, 0x91,
    0x15, 30, 5, 0, 'M', 'a', 'r', 'v', 'e', 'l', 'l', 0,
    '8', '0', '2', '.', '1', '1', ' ', 'S', 'D', 'I', 'O', ' ', 'I', 'D', ':', ' ', '0', 'B', 0, 0xff,
    0x21, 2, 0x0c, 0,
    0x22, 4, 0, 0, 2, 0x32,
    0xff,
};
constexpr uint8_t functionCis[] = {
    0x20, 4, 0xdf, 0x02, 0x03, 0x91,
    0x21, 2, 0x0c, 0,
    0x22, 42,
    1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 10, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0xff,
};

using libertas::le16;
using libertas::put16;
using libertas::le32;
}  // namespace

class LibertasSdio::Functions final : public SdioFunctions {
   public:
    explicit Functions(NetworkSimulation& network) : network(network) {}
    ~Functions() { network.DetachWifi(this); }
    void Attach(SdioCard& owner) {
        card = &owner;
        network.AttachWifi(this, [this] { DropLink(); });
    }

    void DropLink() {
        router.reset();
        const auto data = [](const auto& packet) { return le16(packet, 2) == packetData; };
        if (phase == running && data(input)) input.clear();
        if (!outgoing.empty() && data(outgoing.front())) outputPosition = 0;
        outgoing.erase(std::remove_if(outgoing.begin(), outgoing.end(), data), outgoing.end());
        if (outgoing.empty()) causes &= ~upload;
        if (associated) {
            associated = false;
            network.wifi.Disconnect();
            Queue(packetEvent, {9, 0, 0, 0});
        }
        UpdateIrq();
    }

    void Poll(uint64_t now) {
        this->now = now;
        if (network.Frozen()) return;
        if (associated && network.wifi.Lost(now)) {
            DropLink();
            return;
        }
        if (associated && !Wireless()) {
            associated = false;
            network.wifi.Disconnect();
            router.reset();
            Queue(packetEvent, {9, 0, 0, 0});  // Disassociated.
            return;
        }
        if (!associated) return;
        if (outgoing.size() < maxDataQueued && network.wifi.Protected()) {
            const auto packet = network.wifi.Next();
            if (!packet.empty()) Queue(packetData, libertas::ReceiveFrame(packet));
        }
        if (!router) {
            router = std::make_unique<frondNet::WifiRouter>();
            router->Wireless();
        }
        router->Poll(now);
        std::vector<uint8_t> frame;
        while (outgoing.size() < maxDataQueued && router->Receive(frame)) {
            if (frame.size() < 14 || frame.size() > 1518 || !network.wifi.Receive(frame.data(), true)) continue;
            if (trace) std::fprintf(stderr, "8686 RX %zu bytes EtherType %02x%02x\n",
                                    frame.size(), frame[12], frame[13]);
            Queue(packetData, libertas::ReceiveFrame(frame));
        }
    }

    void DropHost() { router.reset(); }

    void Reset() override {
        phase = helper;
        helperBytes = firmwareBytes = 0;
        registers = {};
        input.clear();
        outgoing.clear();
        outputPosition = 0;
        causes = 0;
        associated = false;
        network.wifi.Disconnect();
        if (!network.Frozen()) DropHost();
        UpdateIrq();
    }

    bool Read(unsigned function, uint32_t address, uint8_t& value) override {
        if (function == 0) {
            if (address == 0x100)
                value = 7;
            else if (address >= 0x109 && address <= 0x10b)
                value = functionCisAddress >> (8 * (address - 0x109));
            else if (address >= commonCisAddress && address - commonCisAddress < sizeof(commonCis))
                value = commonCis[address - commonCisAddress];
            else if (address >= functionCisAddress && address - functionCisAddress < sizeof(functionCis))
                value = functionCis[address - functionCisAddress];
            else return false;
            return true;
        }
        if (address == ioPort) {
            if (!outgoing.empty() && outputPosition < outgoing.front().size())
                value = outgoing.front()[outputPosition++];
            else value = 0;
            return true;
        }
        if (address < 3) value = ioPort >> (8 * address);
        else if (address == 5) value = causes;
        else if (address == 0x10 || address == 0x11)
            value = (phase == firmware ? FirmwareRequest() : 0) >> (8 * (address - 0x10));
        else if (address == 0x20)
            value = 4 | (CanReply() ? 9 : 0) | (outgoing.empty() ? 0 : 2);
        else if (address == 0x34 || address == 0x35 || address == 0x40 || address == 0x41) {
            const uint16_t scratch = !outgoing.empty() ? outgoing.front().size() :
                                                    phase == running ? 0xfedc : 0;
            value = scratch >> (8 * (address & 1));
        } else if (address < registers.size()) {
            value = registers[address];
        } else value = 0;
        return true;
    }

    bool Write(unsigned function, uint32_t address, uint8_t value) override {
        if (function != 1) return false;
        if (address == ioPort) {
            if (input.size() >= maxPacket) return false;
            input.push_back(value);
            return true;
        }
        if (address == 5) {
            causes &= value;
            UpdateIrq();
        } else if (address < registers.size()) {
            registers[address] = value;
            if (address == 4) UpdateIrq();
        }
        return true;
    }

    void FinishTransfer(unsigned function, bool write) override {
        if (function != 1) return;
        if (write && !input.empty()) {
            if (phase == running) ReceivePacket();
            else ReceiveFirmware();
            input.clear();
        } else if (!write && outputPosition) {
            if (outputPosition == outgoing.front().size()) {
                outgoing.pop_front();
                if (outgoing.empty()) causes &= ~upload;
                else causes |= upload;
            }
            outputPosition = 0;
        }
        UpdateIrq();
    }

    void AbortTransfer() override {
        input.clear();
        outputPosition = 0;
    }

    template <bool loading, typename H>
    bool TransferState(H& state) {
        state.Do8(phase).Do32(helperBytes).Do32(firmwareBytes).DoBool(associated)
            .Do8(causes).Do32(outputPosition).Do64(now).DoBuffer(registers.data(), registers.size());
        if (!TransferPacket<loading>(state, input)) return false;
        uint32_t count = outgoing.size();
        state.Do32(count);
        if (count > maxQueued) return false;
        if constexpr (loading) outgoing.resize(count);
        for (auto& packet : outgoing)
            if (!TransferPacket<loading>(state, packet) || packet.size() < 4) return false;
        return phase <= running && helperBytes <= helperLength && firmwareBytes <= firmwareLength &&
               (!associated || (phase == running && outgoing.size() < maxQueued)) &&
               (outgoing.empty() ? outputPosition == 0 :
               outputPosition <= outgoing.front().size());
    }

   private:
    template <bool loading, typename H>
    static bool TransferPacket(H& state, std::vector<uint8_t>& packet) {
        uint32_t size = packet.size();
        state.Do32(size);
        if (size > maxPacket) return false;
        if constexpr (loading) packet.resize(size);
        if (size) state.DoBuffer(packet.data(), size);
        return true;
    }

    bool Wireless() const { return network.GetMode() == NetworkSimulation::wireless; }
    bool CanReply() const { return outgoing.size() < maxQueued - 1; }

    uint16_t FirmwareRequest() const { return firmwareBytes ? firmwareChunk : firstFirmwareChunk; }

    void ReceiveFirmware() {
        if (phase == helper && input.size() >= 4) {
            const auto length = le32(input, 0);
            if (length && length <= 512 && length <= input.size() - 4 &&
                length <= helperLength - helperBytes) {
                helperBytes += length;
            } else if (!length && helperBytes == helperLength) {
                phase = firmware;
                if (trace) std::fprintf(stderr, "8686 helper loaded, %u bytes\n", helperBytes);
            }
        } else if (phase == firmware) {
            const auto length = std::min<uint32_t>(FirmwareRequest(), firmwareLength - firmwareBytes);
            if (input.size() < length || input.size() > ((length + 127) & ~127u)) return;
            firmwareBytes += length;
            if (firmwareBytes == firmwareLength) {
                phase = running;
                if (trace) std::fprintf(stderr, "8686 firmware loaded, %u bytes\n", firmwareBytes);
            }
        }
    }

    void ReceivePacket() {
        const auto length = le16(input, 0);
        if (length < 4 || length > input.size()) return;
        const auto type = le16(input, 2);
        if (type == packetCommand && !CanReply()) return;
        causes |= download;
        if (type == packetCommand && length >= 12) {
            std::vector<uint8_t> command(input.begin() + 4, input.begin() + length);
            const auto declared = le16(command, 2);
            if (declared < 8 || declared > command.size()) return;
            command.resize(declared);
            const auto id = le16(command, 0);
            if (trace) std::fprintf(stderr, "8686 command %04x, %u bytes\n", id, declared);
            const bool wasAssociated = associated;
            Queue(packetCommand, libertas::Reply(command, Wireless(), associated, true, false, &network.wifi));
            if (wasAssociated != associated && !network.Frozen()) {
                if (associated) {
                    if (trace) std::fprintf(stderr, "8686 associated with Frond\n");
                } else DropHost();
            }
        } else if (type == packetData && length >= 28 && associated && Wireless() && !network.Frozen()) {
            const auto offset = le32(input, 12);
            const auto size = le16(input, 16);
            if (offset < 24 || offset > length - 4u || size < 14 || size > 1518 ||
                size > length - 4u - offset) return;
            if (trace) std::fprintf(stderr, "8686 TX %u bytes EtherType %02x%02x\n",
                                    size, input[offset + 16], input[offset + 17]);
            if (!router) {
                router = std::make_unique<frondNet::WifiRouter>();
                router->Wireless();
            }
            if (!network.wifi.Send(input.data() + 4 + offset, size, true)) return;
            router->Input(input.data() + 4 + offset, size, now);
        }
    }

    void Queue(uint16_t type, const std::vector<uint8_t>& payload) {
        if (outgoing.size() >= maxQueued || payload.size() > maxPacket - 4) return;
        std::vector<uint8_t> packet(4);
        put16(packet, 0, payload.size() + 4);
        put16(packet, 2, type);
        packet.insert(packet.end(), payload.begin(), payload.end());
        outgoing.push_back(std::move(packet));
        causes |= upload;
        UpdateIrq();
    }

    void UpdateIrq() {
        libertas::Lab().Trace("Libertas SDIO interrupt", causes & registers[4]);
        card->SetPending(causes & registers[4] ? 2 : 0);
    }

    NetworkSimulation& network;
    SdioCard* card{};
    bool trace = std::getenv("FROND_WIFI_TRACE") != nullptr;
    std::unique_ptr<frondNet::WifiRouter> router;
    uint64_t now = 0;
    enum : uint8_t { helper, firmware, running };
    uint8_t phase = helper;
    uint32_t helperBytes = 0, firmwareBytes = 0;
    bool associated = false;
    std::array<uint8_t, 0x44> registers{};
    uint8_t causes = 0;
    std::vector<uint8_t> input;
    std::deque<std::vector<uint8_t>> outgoing;
    uint32_t outputPosition = 0;
};

LibertasSdio::LibertasSdio(NetworkSimulation& network)
    : functions(std::make_unique<Functions>(network)), card(*functions, 1, commonCisAddress) {
    functions->Attach(card);
}

LibertasSdio::~LibertasSdio() = default;

void LibertasSdio::Poll(uint64_t now) { functions->Poll(now); }
void LibertasSdio::DropHost() { functions->DropHost(); }

template <typename S>
void LibertasSdio::Save(S& state) {
    auto* chunk = state.GetChunk(ChunkType::libertasSdio, 0);
    if (!chunk) return;
    SaveChunkHelper helper(*chunk);
    card.TransferState(helper);
    functions->TransferState<false>(helper);
}

void LibertasSdio::Load(SavestateLoader<ChunkType>& loader) {
    if (!loader.HasChunk(ChunkType::libertasSdio)) {
        card.Reset();
        return;
    }
    auto* chunk = loader.GetChunkOrFail(ChunkType::libertasSdio, 0, "Libertas SDIO");
    if (!chunk) return;
    LoadChunkHelper helper(*chunk);
    card.TransferState(helper);
    if (!functions->TransferState<true>(helper) || chunk->HasError() || !card.StateValid())
        loader.NotifyError();
}

template void LibertasSdio::Save(Savestate<ChunkType>&);
template void LibertasSdio::Save(SavestateProbe<ChunkType>&);
