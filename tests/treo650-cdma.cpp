#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

#include "net/IpNetwork.h"
#include "radio/CdmaModem.h"
#include "savestate/Chunk.h"
#include "savestate/ChunkHelper.h"

namespace {

using frondRadio::CdmaModem;
constexpr uint64_t now = 1'000'000'000;
const std::vector<uint8_t> testAlive{0xfa, 0, 0, 7, 0x79, 0, 0xd2, 4, 0x6e, 0x5f, 0x7e};

class TestNetwork : public frondNet::IpNetwork {
public:
    void Input(const uint8_t*, size_t, uint64_t) override {}
    void Poll(uint64_t) override {}
    void Reset() override { ++resets; }
    bool Receive(std::vector<uint8_t>&) override { return false; }

    unsigned resets = 0;
};

uint16_t Crc(const std::vector<uint8_t>& bytes) {
    uint16_t crc = 0xffff;
    for (auto byte : bytes) {
        crc ^= byte;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc & 1) ? (crc >> 1) ^ 0x8408 : crc >> 1;
    }
    return crc;
}

template <typename Bytes>
std::vector<uint8_t> WireBytes(const Bytes& body) {
    std::vector<uint8_t> plain{0xfa, 0, 0};
    plain.insert(plain.end(), body.begin(), body.end());
    const uint16_t crc = ~Crc(plain);
    plain.push_back(crc & 0xff);
    plain.push_back(crc >> 8);

    std::vector<uint8_t> encoded;
    for (auto byte : plain) {
        if (byte == 0x7d || byte == 0x7e) {
            encoded.push_back(0x7d);
            byte ^= 0x20;
        }
        encoded.push_back(byte);
    }
    encoded.push_back(0x7e);
    return encoded;
}

std::vector<uint8_t> Wire(std::initializer_list<uint8_t> body) {
    return WireBytes(body);
}

template <typename Bytes>
void Send(CdmaModem& modem, const Bytes& bytes) {
    for (auto byte : bytes) modem.Receive(byte, now);
}

std::vector<uint8_t> Drain(CdmaModem& modem, int (CdmaModem::*read)() = &CdmaModem::Read) {
    std::vector<uint8_t> bytes;
    for (int byte; (byte = (modem.*read)()) >= 0;) bytes.push_back(byte);
    return bytes;
}

void TestControl() {
    assert(Wire({7, 0x79, 0, 0xd2, 4}) == testAlive);
    CdmaModem modem(std::make_unique<TestNetwork>());
    Send(modem, testAlive);
    assert(Drain(modem).empty());

    modem.SetPower(true, now);
    auto corrupt = testAlive;
    corrupt[7] ^= 0x80;
    Send(modem, corrupt);
    assert(Drain(modem).empty());
    Send(modem, testAlive);
    assert(Drain(modem) == Wire({0xcf, 0x13, 0, 0}));
    Send(modem, Wire({7, 0x78, 0, 0xff, 1}));
    assert(Drain(modem) == Wire({0xcf, 0x12, 0, 0}));

    Send(modem, Wire({1, 0, 0, 3}));
    assert(Drain(modem) == Wire({0x65, 0, 0, 0, 0, 3}));
    Send(modem, Wire({1, 7, 0}));
    assert((Drain(modem) == Wire({0x65, 0x0f, 0, 0x0f, 0, 0, 2, 0, 0, 0, 0, 0,
                                   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0})));
    assert(modem.Signal() == 24);
    modem.SetSignal(12);
    assert(Drain(modem) == Wire({0x6b, 0x1c, 0, 91, 0, 0, 0, 0, 0}));
    Send(modem, Wire({7, 0x67, 0}));
    assert(Drain(modem) == Wire({0xcf, 4, 0, 91, 0, 0, 0, 0, 0}));
}

void TestProfiles() {
    CdmaModem modem(std::make_unique<TestNetwork>());
    modem.SetPower(true, now);
    Send(modem, Wire({2, 3, 0}));
    const std::array<uint8_t, 38> profiles{0xca, 3, 0, 0, 0, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a};
    assert(Drain(modem) == WireBytes(profiles));

    Send(modem, Wire({2, 2, 0, 1}));
    std::array<uint8_t, 0x8c> profile{0xca, 2, 0};
    constexpr std::string_view identity = "frond@local";
    profile[8] = 1;
    profile[9] = identity.size();
    std::copy(identity.begin(), identity.end(), profile.begin() + 10);
    assert(Drain(modem) == WireBytes(profile));

    Send(modem, Wire({2, 2, 0, 2}));
    assert(Drain(modem) == Wire({0xca, 2, 0, 0x0a}));
}

void TestSavedRadio() {
    CdmaModem modem(std::make_unique<TestNetwork>());
    modem.SetPower(true, now);
    for (size_t i = 0; i < 6; ++i) modem.Receive(testAlive[i], now);

    std::array<uint32_t, 2048> storage{};
    Chunk chunk(storage.size(), storage.data());
    SaveChunkHelper save(chunk);
    modem.SetSignal(12);
    assert(modem.State(save) && modem.SettingsState(save, true) && !chunk.HasError());

    chunk.Reset();
    CdmaModem restored(std::make_unique<TestNetwork>());
    LoadChunkHelper load(chunk);
    assert(restored.State(load) && restored.SettingsState(load, true) && !chunk.HasError());
    assert(restored.Signal() == 12);
    restored.RestoreLinks();
    assert(restored.Powered());
    for (size_t i = 6; i < testAlive.size(); ++i) restored.Receive(testAlive[i], now);
    assert(Drain(restored) == Wire({0xcf, 0x13, 0, 0}));
}

void TestDial() {
    CdmaModem modem(std::make_unique<TestNetwork>());
    modem.SetPower(true, now);
    for (auto byte : std::string_view("ATDT#777\r")) modem.ReceiveData(byte, now);
    auto output = Drain(modem, &CdmaModem::ReadData);
    assert(std::string_view(reinterpret_cast<const char*>(output.data()), output.size()) == "\r\nNO CARRIER\r\n");

    Send(modem, Wire({1, 0, 0, 3}));
    Drain(modem);
    for (auto byte : std::string_view("AT$QCMIP=2;$QCMIPP=1;\r")) modem.ReceiveData(byte, now);
    output = Drain(modem, &CdmaModem::ReadData);
    assert(std::string_view(reinterpret_cast<const char*>(output.data()), output.size()) == "\r\nOK\r\n");
    for (auto byte : std::string_view("ATDT#777\r")) modem.ReceiveData(byte, now);
    output = Drain(modem, &CdmaModem::ReadData);
    const std::string_view connect = "\r\nCONNECT\r\n";
    assert(std::search(output.begin(), output.end(), connect.begin(), connect.end()) != output.end());
    assert(modem.DataConnected());
    auto status = Wire({0x66, 0, 0, 1, 0, 0});
    const auto active = Wire({0x66, 0, 0, 3, 0, 0});
    status.insert(status.end(), active.begin(), active.end());
    assert(Drain(modem) == status);

    modem.Service(now);
    output = Drain(modem, &CdmaModem::ReadData);
    assert(output.size() > 8 && output.front() == 0x7e && output.back() == 0x7e);
    modem.RestoreLinks();
    output = Drain(modem, &CdmaModem::ReadData);
    const std::string_view drop = "\r\nNO CARRIER\r\n";
    assert(std::search(output.begin(), output.end(), drop.begin(), drop.end()) != output.end());
    modem.SetPower(false, now);
    assert(Drain(modem).empty());
}

void TestIdleRestoreOverActiveDial() {
    auto network = std::make_unique<TestNetwork>();
    auto& peer = *network;
    CdmaModem modem(std::move(network));
    modem.SetPower(true, now);
    Send(modem, Wire({1, 0, 0, 3}));
    Drain(modem);
    for (auto byte : std::string_view("AT\r")) modem.ReceiveData(byte, now);

    std::array<uint32_t, 2048> idleStorage{}, activeStorage{};
    Chunk idle(idleStorage.size(), idleStorage.data());
    SaveChunkHelper saveIdle(idle);
    assert(modem.State(saveIdle) && !idle.HasError());
    Drain(modem, &CdmaModem::ReadData);

    for (auto byte : std::string_view("ATDT#777\r")) modem.ReceiveData(byte, now);
    assert(modem.DataConnected());
    Chunk active(activeStorage.size(), activeStorage.data());
    SaveChunkHelper saveActive(active);
    assert(modem.State(saveActive) && !active.HasError());
    const unsigned resets = peer.resets;
    auto load = [&](Chunk& state) {
        state.Reset();
        LoadChunkHelper loader(state);
        assert(modem.State(loader) && !state.HasError());
    };

    modem.BeginIoCheckpoint();
    load(idle);
    load(active);
    modem.EndIoCheckpoint();
    assert(modem.DataConnected() && peer.resets == resets);

    modem.BeginIoCheckpoint();
    load(idle);
    modem.RestoreLinks();
    modem.EndIoCheckpoint();
    assert(!modem.DataConnected() && peer.resets == resets + 1);
    assert(Drain(modem).empty());
    const auto pending = Drain(modem, &CdmaModem::ReadData);
    assert(std::string_view(reinterpret_cast<const char*>(pending.data()), pending.size()) == "\r\nOK\r\n");
}

}

int main() {
    TestControl();
    TestProfiles();
    TestSavedRadio();
    TestDial();
    TestIdleRestoreOverActiveDial();
    std::cout << "Treo 650 CDMA control, 1x dial and saved radio checks passed\n";
}
