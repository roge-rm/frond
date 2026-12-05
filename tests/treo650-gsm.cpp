#include <algorithm>
#include <cassert>
#include <deque>
#include <iostream>
#include <string>
#include <vector>

#include "net/IpNetwork.h"
#include "radio/GsmModem.h"
#include "radio/MmsService.h"
#include "radio/SmsPdu.h"
#include "savestate/Chunk.h"
#include "savestate/ChunkHelper.h"

using frondRadio::CellularLink;
using frondRadio::CellularPacket;
using frondRadio::CellularSignal;
using frondRadio::Cmux;
using frondRadio::CmuxFrame;
using frondRadio::GsmModem;

namespace {

class TestNetwork : public frondNet::IpNetwork {
public:
    void Input(const uint8_t*, size_t, uint64_t) override {}
    void Poll(uint64_t) override { ++polls; }
    void Reset() override { ++resets; }
    unsigned polls = 0, resets = 0;
    bool Receive(std::vector<uint8_t>&) override { return false; }
};

std::vector<uint8_t> Drain(GsmModem& modem) {
    std::vector<uint8_t> result;
    for (int byte; (byte = modem.Read()) >= 0;) result.push_back(byte);
    return result;
}

std::vector<CmuxFrame> Decode(const std::vector<uint8_t>& bytes, unsigned limit = 31) {
    Cmux decoder(limit);
    std::vector<CmuxFrame> frames;
    for (const auto byte : bytes)
        if (auto frame = decoder.Receive(byte)) frames.push_back(std::move(*frame));
    return frames;
}

void Send(GsmModem& modem, unsigned channel, uint8_t control, std::string_view data = {}, uint64_t now = 1'000'000'000) {
    for (auto byte : Cmux::Encode((channel << 2) | 3, control,
                                  reinterpret_cast<const uint8_t*>(data.data()), data.size()))
        modem.Receive(byte, now);
}

std::string At(GsmModem& modem, unsigned channel, std::string_view command, uint64_t now = 1'000'000'000) {
    constexpr size_t maxPayload = 31;
    while (!command.empty()) {
        const auto size = std::min(maxPayload, command.size());
        Send(modem, channel, Cmux::uih, command.substr(0, size), now);
        command.remove_prefix(size);
    }
    std::string result;
    for (const auto& frame : Decode(Drain(modem))) {
        assert(frame.Channel() == channel && frame.Type() == Cmux::uih);
        result.append(frame.payload.begin(), frame.payload.end());
    }
    return result;
}

void TestFraming() {
    const std::vector<uint8_t> sabm = {0xf9, 3, 0x3f, 1, 0x1c, 0xf9};
    assert(Cmux::Encode(3, 0x3f, nullptr, 0) == sabm);
    const auto frame = Decode(sabm);
    assert(frame.size() == 1 && frame.front().Type() == Cmux::sabm);
    auto corrupted = sabm;
    corrupted[4] ^= 0x80;
    corrupted.insert(corrupted.end(), sabm.begin(), sabm.end());
    assert(Decode(corrupted).size() == 1);

    std::vector<uint8_t> binary(270, Cmux::flag);
    for (uint8_t control : {Cmux::uih, uint8_t(0x03)}) {
        const auto encoded = Cmux::Encode(9, control, binary.data(), binary.size());
        const auto decoded = Decode(encoded, 270);
        assert(decoded.size() == 1 && decoded.front().payload == binary);
    }
}

void TestModem() {
    GsmModem modem(std::make_unique<TestNetwork>());
    modem.SetPower(true, 0);
    modem.Service(1'000'000'000);
    const auto ready = Drain(modem);
    assert(std::string(ready.begin(), ready.end()) == "*MRDY: 1\r\n");
    for (const uint8_t byte : std::string("AT+CMUX=0,0,5,31,10,3,30,10\r")) modem.Receive(byte, 1'000'000'000);
    const auto plain = Drain(modem);
    assert(std::string(plain.begin(), plain.end()) == "OK\r\n");
    Send(modem, 1, 0x3f);
    const auto denied = Decode(Drain(modem));
    assert(denied.size() == 1 && denied.front().Type() == Cmux::dm);
    for (unsigned channel : {0, 1, 2}) {
        Send(modem, channel, 0x3f);
        const auto answer = Decode(Drain(modem));
        assert(answer.size() == 1 && answer.front().Channel() == channel);
        assert(answer.front().Type() == Cmux::ua && answer.front().CommandFromInitiator());
    }
    Send(modem, 0, Cmux::uih, std::string_view("\xe3\x05\x07\x8d", 4));
    const auto status = Decode(Drain(modem));
    assert(status.size() == 1 && status.front().payload == (std::vector<uint8_t>{0xe1, 5, 7, 0x8d}));
    assert(At(modem, 1, "AT+CFUN=1\r") == "\r\nOK\r\n");
    assert(At(modem, 1, "AT+CPIN?\r") == "\r\n+CPIN: READY\r\nOK\r\n");
    assert(At(modem, 1, "AT+CREG?\r") == "\r\n+CREG: 0,2\r\nOK\r\n");
    for (const auto& [ms, status] : {std::pair{1250u, "*MRDY: 1"}, {1300u, "*MRDY: 4"},
             {1350u, "*MRDY: 2"}, {1400u, "*MRDY: 3"}, {1650u, "+CREG: 1"}}) {
        modem.Service(uint64_t(ms) * 1'000'000);
        std::string notice;
        for (const auto& frame : Decode(Drain(modem))) {
            assert(frame.Channel() == 1 && frame.Type() == Cmux::uih);
            notice.append(frame.payload.begin(), frame.payload.end());
        }
        assert(notice.find(status) != std::string::npos);
    }
    constexpr auto registeredAt = 1'650'000'000;
    assert(At(modem, 1, "AT+CREG?\r", registeredAt) == "\r\n+CREG: 0,1\r\nOK\r\n");
    assert(At(modem, 1, "AT+VGR=6;+VGT=4;+CREG=2;+CGREG=2;*MVMIND=1;*MVCHN=0;+CUSD=1;*MCAM=1;+CCWA=1;+CCWE=0;\r",
              registeredAt) == "\r\nOK\r\n");
    assert(At(modem, 1, "AT+CREG?\r", registeredAt) == "\r\n+CREG: 2,1,\"0001\",\"0001\"\r\nOK\r\n");
    assert(At(modem, 1, "AT+CGDCONT=1,\"IP\",\"frond\",,0,0\r", registeredAt) == "\r\nOK\r\n");
    assert(At(modem, 2, "ATDT*99***1#\r", registeredAt) == "\r\nCONNECT\r\n");
    modem.Service(registeredAt);
    const auto ppp = Decode(Drain(modem));
    assert(ppp.size() == 1 && ppp.front().Channel() == 2);
    assert(ppp.front().payload.front() == 0x7e);
    Send(modem, 2, 0x53, {}, registeredAt);
    const auto closed = Decode(Drain(modem));
    assert(closed.size() == 1 && closed.front().Type() == Cmux::ua);
    assert(At(modem, 1, " ATH \r", registeredAt) == "\r\nOK\r\n");
    assert(At(modem, 1, "AT+CFUN=4\r", registeredAt) == "\r\nOK\r\n");
    assert(At(modem, 1, "AT+CFUN?\r", registeredAt) == "\r\n+CFUN: 4\r\nOK\r\n");
    assert(At(modem, 1, "AT+CGREG?\r", registeredAt) == "\r\n+CGREG: 2,0\r\nOK\r\n");
    modem.SetPower(false, registeredAt);
    assert(!modem.Powered() && !modem.Pending());
}

class TestLink : public CellularLink {
public:
    TestLink(std::deque<CellularPacket>& transmit, std::deque<CellularPacket>& receive, bool first)
        : transmit(transmit), receive(receive), first(first) {}
    bool Send(CellularSignal signal, const std::vector<uint8_t>& data) override {
        transmit.push_back({signal, data});
        return true;
    }
    bool Receive(CellularPacket& packet) override {
        if (receive.empty()) return false;
        packet = std::move(receive.front());
        receive.pop_front();
        return true;
    }
    std::string_view Line() const override { return first ? "+12025550101" : "+12025550102"; }
    std::string_view PeerLine() const override { return first ? "+12025550102" : "+12025550101"; }

private:
    std::deque<CellularPacket>& transmit;
    std::deque<CellularPacket>& receive;
    bool first;
};

void Register(GsmModem& modem) {
    modem.SetPower(true, 0);
    modem.Service(1'000'000'000);
    Drain(modem);
    for (const uint8_t byte : std::string("AT+CMUX=0,0,5,31,10,3,30,10\r"))
        modem.Receive(byte, 1'000'000'000);
    Drain(modem);
    for (unsigned channel : {0, 1}) Send(modem, channel, 0x3f);
    Drain(modem);
    assert(At(modem, 1, "AT+CFUN=1\r") == "\r\nOK\r\n");
    for (unsigned ms : {1250u, 1300u, 1350u, 1400u, 1650u}) {
        modem.Service(uint64_t(ms) * 1'000'000);
        Drain(modem);
    }
}

std::string Notifications(GsmModem& modem, uint64_t now) {
    assert(modem.PollPeer(now));
    std::string notices;
    for (const auto& frame : Decode(Drain(modem))) {
        assert(frame.Channel() == 1 && frame.Type() == Cmux::uih);
        notices.append(frame.payload.begin(), frame.payload.end());
    }
    return notices;
}

void TestMessagingCentre() {
    using frondRadio::MessageKind;
    using frondRadio::MessagingRouter;
    using frondRadio::MmsService;
    struct TestRouter final : MessagingRouter {
        bool fail = false;
        bool Acknowledge(std::string_view recipient, uint64_t id) override {
            return !fail && MessagingRouter::Acknowledge(recipient, id);
        }
    };
    auto router = std::make_shared<TestRouter>();
    GsmModem guest(std::make_unique<TestNetwork>());
    constexpr auto phone = "+12025550101", centre = "+12025550102";
    assert(guest.SetMessagingRouter(router, phone, {true, true}));
    assert(router->Configure(centre, {true, true}));
    auto incoming = frondRadio::MakeSmsDeliver("0011000B912120550501F10000AA0141", 15, centre);
    assert(incoming);
    assert(router->Submit(phone, MessageKind::Sms, incoming->deliver) == MessagingRouter::Result::Accepted);
    assert(!guest.PollPeer(1'000'000'000) && router->Pending(phone));
    Register(guest);
    assert(At(guest, 1, "AT+CNMI=2,2,0,0,0\r", 1'700'000'000) == "\r\nOK\r\n");
    router->fail = true;
    assert(!guest.PollPeer(1'790'000'000) && Drain(guest).empty() && router->Pending(phone));
    router->fail = false;
    assert(Notifications(guest, 1'800'000'000).find("F20000") != std::string::npos);
    assert(!router->Pending(phone));

    Send(guest, 1, Cmux::disc | 0x10, {}, 1'810'000'000);
    Drain(guest);
    assert(router->Submit(phone, MessageKind::Sms, incoming->deliver) == MessagingRouter::Result::Accepted);
    assert(!guest.PollPeer(1'820'000'000) && Drain(guest).empty() && router->Pending(phone));
    Send(guest, 1, Cmux::sabm | 0x10, {}, 1'830'000'000);
    Drain(guest);
    const auto afterOpen = Notifications(guest, 1'840'000'000);
    const auto cmt = afterOpen.find("+CMT:");
    assert(cmt != std::string::npos && afterOpen.find("+CMT:", cmt + 5) == std::string::npos);
    assert(!router->Pending(phone));

    assert(At(guest, 1, "AT+CMGS=15\r", 1'900'000'000) == "\r\n> ");
    assert(At(guest, 1, "0011000B912120550501F20000AA0141\x1a", 1'900'000'000) == "\r\n+CMGS: 0\r\nOK\r\n");
    const auto sms = router->Pending(centre);
    assert(sms && sms->kind == MessageKind::Sms);
    assert(router->Acknowledge(centre, sms->id) && !router->Acknowledge(centre, sms->id));

    MmsService mms(router);
    const std::vector<uint8_t> jpeg{0xff, 0xd8, 0x46, 0x72, 0x6f, 0x6e, 0x64, 0xff, 0xd9};
    assert(mms.SendJpeg(centre, phone, "Probe picture", jpeg));
    const auto push = router->Pending(phone);
    assert(push && push->kind == MessageKind::Mms && (push->pdu[1] & 0x40));
    const std::vector<uint8_t> wapPort{6, 5, 4, 0x0b, 0x84, 0x23, 0xf0};
    assert(push->pdu.size() > 27 && push->pdu[19] == push->pdu.size() - 20);
    assert(std::equal(wapPort.begin(), wapPort.end(), push->pdu.begin() + 20));
    assert(mms.Get(centre, "1").status == 404);
    const auto retrieve = mms.Get(phone, "1");
    assert(retrieve.status == 200);
    assert(std::search(retrieve.body.begin(), retrieve.body.end(), jpeg.begin(), jpeg.end()) != retrieve.body.end());
    assert(router->Configure(phone, {true, false}) && !router->Pending(phone));
    assert(router->Submit(phone, MessageKind::Sms, incoming->deliver) == MessagingRouter::Result::Accepted);
    assert(router->Pending(phone)->kind == MessageKind::Sms);
    assert(router->Configure(phone, {true, true}));
    assert(Notifications(guest, 2'000'000'000).find("0B84") != std::string::npos);

    std::vector<uint8_t> send{0x8c,0x80,0x98,'g','1',0,0x8d,0x90,0x97};
    send.insert(send.end(), centre, centre + std::char_traits<char>::length(centre) + 1);
    const auto multipart = std::find(retrieve.body.begin(), retrieve.body.end(), uint8_t{0xa3});
    assert(multipart != retrieve.body.end());
    send.push_back(0x84);
    send.insert(send.end(), multipart, retrieve.body.end());
    const auto first = mms.Post(phone, send);
    const auto duplicate = mms.Post(phone, send);
    assert(first.status == 200 && !first.body.empty() && first.body == duplicate.body);
    auto changedContents = send;
    changedContents.back() ^= 1;
    assert(mms.Post(phone, changedContents).body != first.body);
    constexpr auto other = "+12025550103";
    assert(router->Configure(other, {true, true}));
    auto changedRecipient = send;
    changedRecipient[9 + std::char_traits<char>::length(centre) - 1] = '3';
    assert(mms.Post(phone, changedRecipient).body != first.body);
    assert(!router->Pending(other));
    const auto sent = mms.Get(centre, "2");
    assert(sent.status == 200);
    assert(std::search(sent.body.begin(), sent.body.end(), jpeg.begin(), jpeg.end()) != sent.body.end());
    const auto sentNotice = router->Pending(centre);
    assert(sentNotice && sentNotice->kind == MessageKind::Mms);
    assert(router->Acknowledge(centre, sentNotice->id) && !router->Pending(centre));
}

void TestMmsSizeLimit() {
    using frondRadio::MessagingRouter;
    using frondRadio::MmsService;
    auto router = std::make_shared<MessagingRouter>();
    MmsService service(router);
    constexpr auto phone = "+12025550101", centre = "+12025550102";
    assert(router->Configure(phone, {true, true}));
    std::vector<uint8_t> jpeg(16384, 0xab);
    jpeg[0] = 0xff;
    jpeg[1] = 0xd8;
    assert(service.SendJpeg(centre, phone, "Picture", jpeg));
    const auto length = service.Get(phone, "1").body.size();
    const auto overhead = length - jpeg.size();
    assert(overhead < 256 && router->Acknowledge(phone, router->Pending(phone)->id));
    jpeg.resize(MmsService::maxMessageBytes - overhead + 1, 0xab);
    assert(!service.SendJpeg(centre, phone, "Picture", jpeg) && !router->Pending(phone));
    jpeg.pop_back();
    assert(service.SendJpeg(centre, phone, "Picture", jpeg));
    const auto full = service.Get(phone, "2");
    assert(full.status == 200 && full.body.size() == MmsService::maxMessageBytes);
    assert(router->Acknowledge(phone, router->Pending(phone)->id));
    assert(router->Configure(centre, {true, true}));

    const auto multipart = std::find(full.body.begin(), full.body.end(), uint8_t{0xa3});
    assert(multipart != full.body.end());
    std::vector<uint8_t> post{0x8c,0x80,0x98,'g','1',0,0x8d,0x90,0x97};
    post.insert(post.end(), centre, centre + std::char_traits<char>::length(centre) + 1);
    post.insert(post.end(), {0x96, 'P', 'i', 'c', 't', 'u', 'r', 'e', 0, 0x84});
    post.insert(post.end(), multipart, full.body.end());
    post.push_back(0xab);
    assert(post.size() < MmsService::maxMessageBytes);
    assert(service.Post(phone, post).body.back() == 0x84 && !router->Pending(centre));
    post.pop_back();
    assert(service.Post(phone, post).status == 200 && router->Pending(centre));
    assert(service.Get(centre, "3").body.size() == MmsService::maxMessageBytes);
}

void TestRadioState() {
    GsmModem modem(std::make_unique<TestNetwork>());
    Register(modem);
    constexpr auto now = 2'000'000'000;
    assert(At(modem, 1, "AT+CREG=2\r", now) == "\r\nOK\r\n");
    const std::string query = "AT+CREG?\r";
    const auto frame = Cmux::Encode(7, Cmux::uih,
                                   reinterpret_cast<const uint8_t*>(query.data()), query.size());
    for (size_t i = 0; i < 6; ++i) modem.Receive(frame[i], now);

    std::array<uint32_t, 2048> storage{};
    Chunk state(storage.size(), storage.data());
    SaveChunkHelper save(state);
    assert(modem.State(save) && !state.HasError());
    state.Reset();
    GsmModem restored(std::make_unique<TestNetwork>());
    LoadChunkHelper load(state);
    assert(restored.State(load) && !state.HasError());
    restored.RestoreLinks();
    assert(restored.Powered());

    for (size_t i = 6; i < frame.size(); ++i) restored.Receive(frame[i], now);
    assert(At(restored, 1, "", now) == "\r\n+CREG: 2,1,\"0001\",\"0001\"\r\nOK\r\n");
    assert(At(restored, 1, "AT+CFUN?\r", now) == "\r\n+CFUN: 1\r\nOK\r\n");
}

void TestDeviceEmulatorRadio() {
    using frondRadio::CaifFrame;
    std::deque<CellularPacket> wmToTreo, treoToWm;
    constexpr auto protocol = GsmModem::Protocol::deviceEmulator;
    GsmModem wm(std::make_unique<TestNetwork>(),
                std::make_unique<TestLink>(wmToTreo, treoToWm, true), protocol);
    GsmModem treo({}, std::make_unique<TestLink>(treoToWm, wmToTreo, false));
    Register(treo);
    uint64_t now = 2'000'000'000;
    wm.SetPower(true, now);
    const auto send = [&](uint8_t channel, const std::vector<uint8_t>& bytes) {
        for (const auto byte : CaifFrame::Encode(channel, bytes.data(), bytes.size())) wm.Receive(byte, now);
    };
    const auto drain = [](GsmModem& modem) {
        CaifFrame decoder;
        std::string result;
        for (const auto byte : Drain(modem)) {
            if (auto f = decoder.Receive(byte)) {
                assert(f->at(0) == 0x81 && f->at(1) == 0);
                result.append(f->begin() + 2, f->end());
            }
        }
        return result;
    };
    const auto at = [&](std::string_view command) {
        std::vector<uint8_t> data{0};
        data.insert(data.end(), command.begin(), command.end());
        send(0x81, data);
        return drain(wm);
    };
    const std::vector<uint8_t> ping{2, 5, 0, 0, 3, 1, 0xd2, 2};
    for (size_t i = 0; i < ping.size(); ++i)
        wm.Receive(ping[i] ^ (i == 6 ? 1 : 0), now);
    assert(!wm.Pending());
    for (const auto byte : ping) wm.Receive(byte, now);
    const uint8_t pong[]{0x23, 1};
    assert(Drain(wm) == CaifFrame::Encode(0, pong, sizeof pong));
    send(0, {1, 1});
    send(0, {0, 0x31, 9, 0});
    const uint8_t open[]{0x20, 0x31, 9, 0, 1};
    assert(Drain(wm) == CaifFrame::Encode(0, open, sizeof open));
    assert(at("AT+CFUN=1\r").find("OK") != std::string::npos);
    now += 300'000'000;
    wm.Service(now);
    assert(drain(wm).find("*EREG: 1") != std::string::npos);
    assert(at("AT+CPIN?\r").find("+CPIN: READY") != std::string::npos);
    assert(at("AT+CREG?\r").find("+CREG: 0,1") != std::string::npos);
    assert(at("AT+CNMI=2,2,0,1,0\r").find("OK") != std::string::npos);
    assert(At(treo, 1, "AT+CNMI=2,2,0,0,0\r", now).find("OK") != std::string::npos);

    assert(at("AT+CMGS=15\r").find("> ") != std::string::npos);
    assert(at("0011000B912120550501F20000AA0141\x1a").find("+CMGS: 0") != std::string::npos);
    assert(Notifications(treo, now).find("+CMT:") != std::string::npos);
    assert(At(treo, 1, "AT+CMGS=15\r", now).find("> ") != std::string::npos);
    assert(At(treo, 1, "0011000B912120550501F10000AA0142\x1a", now).find("+CMGS: 0") != std::string::npos);
    wm.PollPeer(now);
    assert(drain(wm).find("+CMT:") != std::string::npos);

    assert(at("AT*ECAM=1\r").find("OK") != std::string::npos);
    assert(at("ATD2025550102;\r").find("*ECAV:") != std::string::npos);
    now += 20'000'000;
    assert(Notifications(treo, now).find("RING") != std::string::npos);
    assert(At(treo, 1, "ATA\r", now).find("OK") != std::string::npos);
    wm.PollPeer(now);
    assert(drain(wm).find("CONNECT") != std::string::npos);
    assert(wm.VoiceActive() && treo.VoiceActive());
    for (int16_t i = 1; i <= 160; ++i) {
        wm.SendVoice(i);
        treo.SendVoice(-i);
    }
    now += 20'000'000;
    treo.PollPeer(now);
    wm.PollPeer(now);
    for (int16_t i = 1; i <= 160; ++i) {
        assert(treo.ReceiveVoice() == i);
        assert(wm.ReceiveVoice() == -i);
    }
    assert(at("AT*EVH\r").find("OK") != std::string::npos);
    now += 20'000'000;
    assert(Notifications(treo, now).find("NO CARRIER") != std::string::npos);

    assert(At(treo, 1, "ATD2025550101;\r", now).find("OK") != std::string::npos);
    wm.PollPeer(now);
    assert(drain(wm).find("+CRING: VOICE") != std::string::npos);
    assert(at("AT*EVA\r").find("OK") != std::string::npos);
    now += 20'000'000;
    assert(Notifications(treo, now).find("CONNECT") != std::string::npos);
    assert(wm.VoiceActive() && treo.VoiceActive());
    assert(at("AT+CGATT=0;+CFUN=0\r").find("OK") != std::string::npos);
    now += 20'000'000;
    assert(Notifications(treo, now).find("NO CARRIER") != std::string::npos);
    assert(!wm.VoiceActive() && !treo.VoiceActive());
    assert(at("AT+CFUN?\r").find("+CFUN: 0") != std::string::npos);
}

void TestLocalServices() {
    assert(!CellularLink::Local("0:10001"));
    assert(!CellularLink::Local("10000:10000"));
    assert(!CellularLink::Local("10000:65536"));
    std::deque<CellularPacket> leftToRight, rightToLeft;
    auto network = std::make_unique<TestNetwork>();
    auto& localNetwork = *network;
    auto leftOwner = std::make_unique<GsmModem>(
        std::move(network), std::make_unique<TestLink>(leftToRight, rightToLeft, true));
    auto& left = *leftOwner;
    GsmModem right({}, std::make_unique<TestLink>(rightToLeft, leftToRight, false));
    std::array<uint32_t, 2048> baselineBytes{};
    Chunk baseline(baselineBytes.size(), baselineBytes.data());
    SaveChunkHelper baselineSave(baseline);
    assert(left.State(baselineSave) && !baseline.HasError());

    Register(left);
    Register(right);
    constexpr auto now = 2'000'000'000;
    assert(At(right, 1, "AT+CNMI=2,2,0,0,0\r", now) == "\r\nOK\r\n");
    assert(At(left, 1, "AT+CMGS=15\r", now) == "\r\n> ");
    assert(At(left, 1, "0011000B912120550501F20000AA0141\x1a", now) == "\r\n+CMGS: 0\r\nOK\r\n");
    assert(Notifications(right, now) == "\r\n+CMT: ,20\r\n00040B912120550501F10000501010000000000141\r\n");
    assert(At(left, 1, "AT+CMGS=15\r", now) == "\r\n> ");
    assert(At(left, 1, "0011\x1a", now) == "\r\n+CMS ERROR: 330\r\n");
    assert(leftToRight.empty());

    assert(At(right, 1, "AT+CLIP=1\r", now) == "\r\nOK\r\n");
    assert(At(left, 1, "AT*MCAM=1\r", now) == "\r\nOK\r\n");
    assert(At(left, 1, "ATD2025550102;\r", now) ==
           "\r\n*MCAM: 1,1,1,,,2025550102,129\r\n\r\nOK\r\n");
    assert(Notifications(right, now + 20'000'000) == "\r\nRING\r\n\r\n+CLIP: \"+12025550101\",145\r\n");
    assert(At(right, 1, "ATA\r", now + 20'000'000) == "\r\nOK\r\n");
    assert(Notifications(left, now + 20'000'000) == "\r\n*MCAM: 1,3,1,,\r\n\r\nCONNECT\r\n");
    assert(At(left, 1, "AT*MCAM=0\r", now + 20'000'000) == "\r\nOK\r\n");
    assert(At(left, 1, "AT+CLCC\r", now + 20'000'000) ==
           "\r\n+CLCC: 1,0,0,0,0,\"+12025550102\",145\r\nOK\r\n");
    assert(left.VoiceActive() && right.VoiceActive());
    Send(left, 2, 0x3f, {}, now);
    Drain(left);
    assert(At(left, 2, "ATD*99#\r", now) == "\r\nCONNECT\r\n");
    for (int16_t sample = 100; sample < 260; ++sample) right.SendVoice(sample);
    assert(!left.PollPeer(now + 30'000'000));
    left.SendVoice(900);

    left.BeginIoCheckpoint();
    std::array<uint32_t, 2048> storage{};
    Chunk state(storage.size(), storage.data());
    SaveChunkHelper save(state);
    assert(left.State(save) && !state.HasError());
    left.BeforeReset();
    baseline.Reset();
    LoadChunkHelper speculative(baseline);
    assert(left.State(speculative) && !baseline.HasError());
    assert(left.ReceiveVoice() == 0 && left.Read() < 0);
    left.SendVoice(-111);
    Send(left, 2, 0x53, {}, now);
    left.Service(now + 31'000'000);
    assert(localNetwork.resets == 0 && localNetwork.polls == 0);
    state.Reset();
    LoadChunkHelper load(state);
    assert(left.State(load) && !state.HasError());
    left.EndIoCheckpoint();

    state.Reset();
    GsmModem reopened(std::make_unique<TestNetwork>());
    LoadChunkHelper fresh(state);
    assert(reopened.State(fresh) && !state.HasError());
    reopened.RestoreLinks();
    assert(!reopened.VoiceActive());
    const auto disconnect = Decode(Drain(reopened));
    assert(!disconnect.empty() && disconnect.front().Channel() == 2);
    assert(disconnect.front().Type() == Cmux::disc);

    assert(left.VoiceActive() && right.VoiceActive());
    for (int16_t sample = 100; sample < 260; ++sample) assert(left.ReceiveVoice() == sample);
    assert(left.ReceiveVoice() == 0);
    left.Service(now + 31'000'000);
    const auto initialLcp = Decode(Drain(left));
    assert(!initialLcp.empty() && initialLcp.front().Channel() == 2);
    assert(initialLcp.front().payload.front() == 0x7e && localNetwork.resets == 0);
    for (int i = 0; i < 159; ++i) left.SendVoice(900);
    assert(!right.PollPeer(now + 31'000'000));
    for (int i = 0; i < 160; ++i) assert(right.ReceiveVoice() == 900);
    assert(right.ReceiveVoice() == 0);

    for (int16_t sample = -80; sample < 80; ++sample) left.SendVoice(sample * 100);
    assert(!right.PollPeer(now + 42'000'000));
    for (int16_t sample = -80; sample < 80; ++sample) assert(right.ReceiveVoice() == sample * 100);
    assert(right.ReceiveVoice() == 0);
    assert(At(right, 1, "ATH\r", now + 45'000'000) == "\r\nOK\r\n");
    assert(Notifications(left, now + 45'000'000) == "\r\nNO CARRIER\r\n");
    assert(!left.VoiceActive() && !right.VoiceActive());
    assert(At(left, 1, "AT+CLCC\r", now + 45'000'000) == "\r\nOK\r\n");
    assert(At(left, 1, "ATD2025550102;\r", now + 60'000'000) == "\r\nOK\r\n");
    assert(!Notifications(right, now + 60'000'000).empty());
    assert(At(right, 1, "ATA\r", now + 61'000'000) == "\r\nOK\r\n");
    left.PollPeer(now + 61'000'000);
    assert(left.VoiceActive() && right.VoiceActive());
    left.BeforeReset();
    baseline.Reset();
    LoadChunkHelper reset(baseline);
    assert(left.State(reset) && !baseline.HasError());
    assert(!left.Powered() && !left.VoiceActive());
    assert(localNetwork.resets == 1);
    assert(Notifications(right, now + 72'000'000) == "\r\nNO CARRIER\r\n");
    assert(!right.VoiceActive());

    Register(left);
    assert(At(left, 1, "ATD2025550102;\r", now + 90'000'000) == "\r\nOK\r\n");
    assert(!Notifications(right, now + 90'000'000).empty());
    assert(At(right, 1, "ATA\r", now + 91'000'000) == "\r\nOK\r\n");
    left.PollPeer(now + 91'000'000);
    assert(left.VoiceActive() && right.VoiceActive());
    leftOwner.reset();
    assert(Notifications(right, now + 101'000'000) == "\r\nNO CARRIER\r\n");
    assert(!right.VoiceActive());

}

} // namespace

int main() {
    TestFraming();
    TestModem();
    TestLocalServices();
    TestDeviceEmulatorRadio();
    TestMessagingCentre();
    TestMmsSizeLimit();
    TestRadioState();
    std::cout << "Treo 650 and Device Emulator GSM framing and modem checks passed\n";
}
