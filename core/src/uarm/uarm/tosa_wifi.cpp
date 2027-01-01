#include "tosa_wifi.h"

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

#include "NetworkSimulation.h"
#include "net/WifiRouter.h"
#include "savestate/savestateAll.h"

namespace {
constexpr uint64_t pollNs = 1'000'000;
constexpr uint32_t maxAdapterBytes = 1024, maxFlightBytes = 6144;
constexpr uint32_t wifiStateVersion = 0;

enum class PacketResult { ack, nak, stall, noAnswer };

struct UsbPacket {
    unsigned address, endpoint, direction;
    bool toggle, lowSpeed;
    unsigned requested;
    std::vector<uint8_t> bytes;
};

struct UsbReply {
    PacketResult result;
    bool toggle;
    std::vector<uint8_t> bytes;
};
}

TosaWifi::TosaWifi(NetworkSimulation& config, GetEmuTime clock, std::function<void()> wake)
    : network(config), time(clock), reschedule(std::move(wake)) {
    adapter.setMac({0x02, 0x46, 0x52, 0, 0, 0x6});
    adapter.setNetworkAvailable(network.GetMode() == NetworkSimulation::wireless);
    adapter.setTxSink([this](const std::vector<uint8_t>& frame) {
        if (network.GetMode() != NetworkSimulation::wireless || network.Frozen() ||
            !adapter.linkUp())
            return;
        if (hostDropPending) DropHost();
        if (!router) { router = std::make_unique<frondNet::WifiRouter>(); router->Wireless(); }
        if (!router->Valid()) return;
        pollAt = time.getTimeF(time.userdata);
        router->Input(frame.data(), frame.size(), pollAt);
        reschedule();
    });
}

TosaWifi::~TosaWifi() = default;

int TosaWifi::Packet(unsigned address, unsigned endpoint, unsigned pid, uint8_t* data,
                     unsigned length) {
    return PacketWithToggle(address, endpoint, pid, false, data, length);
}

int TosaWifi::PacketWithToggle(unsigned address, unsigned endpoint, unsigned pid, bool toggle,
                               uint8_t* data, unsigned length) {
    if (length > 64 || pid > 2) return stall;
    UsbPacket packet{address, endpoint, pid, toggle, false, length, {}};
    if (pid != 2 && length) packet.bytes.assign(data, data + length);
    auto reply = adapter.packet<UsbReply>(packet);
    switch (reply.result) {
        case PacketResult::ack:
            if (pid != 2) return length;
            if (!reply.bytes.empty()) std::memcpy(data, reply.bytes.data(), reply.bytes.size());
            return reply.bytes.size();
        case PacketResult::nak: return nak;
        case PacketResult::stall: return stall;
        case PacketResult::noAnswer: return noResponse;
    }
    return noResponse;
}

void TosaWifi::Reset() {
    adapter.detach();
    DropHost();
}

void TosaWifi::SyncNetworkMode() {
    if (network.Frozen()) return;
    if (hostDropPending || network.GetMode() != NetworkSimulation::wireless) DropHost();
    adapter.setNetworkAvailable(network.GetMode() == NetworkSimulation::wireless);
}

void TosaWifi::Service(uint64_t now) {
    if (now < Wake()) return;
    pollAt = now + pollNs;
    router->Poll(now);
    std::vector<uint8_t> frame;
    for (unsigned i = 0; i < 16 && router->Receive(frame); ++i)
        adapter.receive(frame.data(), frame.size());
}

uint64_t TosaWifi::Wake() const {
    return !network.Frozen() && !hostDropPending && router && adapter.linkUp() &&
                   network.GetMode() == NetworkSimulation::wireless ? pollAt : UINT64_MAX;
}

void TosaWifi::DropHost() {
    if (network.Frozen()) {
        hostDropPending = bool(router);
        return;
    }
    router.reset();
    pollAt = UINT64_MAX;
    hostDropPending = false;
}

std::function<void()> TosaWifi::CaptureHostState() {
    return [this, pending = hostDropPending] { hostDropPending = pending; };
}

template <typename T> void TosaWifi::Save(T& state) {
    auto* chunk = state.GetChunk(ChunkType::tosaWifi, wifiStateVersion);
    if (!chunk) return;
    auto bytes = adapter.save();
    auto bus = adapter.bus();
    uint32_t size = bytes.size(), flightSize = bus.flight.size();
    uint8_t address = bus.address, configuration = bus.configuration;
    uint8_t flags = bus.haltIn | (bus.haltOut << 1) | (bus.outToggle << 2);
    SaveChunkHelper helper(*chunk);
    helper.Do32(size).DoBuffer(bytes.data(), size).Do8(address).Do8(configuration).Do8(flags)
        .Do32(flightSize).DoBuffer(bus.flight.data(), flightSize);
}

void TosaWifi::Load(SavestateLoader<ChunkType>& loader) {
    if (!loader.HasChunk(ChunkType::tosaWifi)) {
        adapter.detach();
        return;
    }
    auto* chunk = loader.GetChunkOrFail(ChunkType::tosaWifi, wifiStateVersion, "Tosa Wi-Fi");
    if (!chunk) return;
    uint32_t size{}, flightSize{};
    uint8_t address{}, configuration{}, flags{};
    LoadChunkHelper helper(*chunk);
    helper.Do32(size);
    if (size > maxAdapterBytes) return loader.NotifyError();
    std::vector<uint8_t> bytes(size);
    helper.DoBuffer(bytes.data(), size).Do8(address).Do8(configuration).Do8(flags).Do32(flightSize);
    if (flightSize > maxFlightBytes || (flags & ~7)) return loader.NotifyError();
    UsbPrism2Adapter::Bus bus{address, configuration, bool(flags & 1), bool(flags & 2),
                            bool(flags & 4), std::vector<uint8_t>(flightSize)};
    helper.DoBuffer(bus.flight.data(), flightSize);
    UsbPrism2Adapter check(UsbPrism2Adapter::Model::tosa);
    if (chunk->HasError() || !check.load(bytes.data(), size) || !check.setBus(bus))
        return loader.NotifyError();
    adapter.load(bytes.data(), size);
    adapter.setBus(bus);
}

template void TosaWifi::Save(Savestate<ChunkType>&);
template void TosaWifi::Save(SavestateProbe<ChunkType>&);
