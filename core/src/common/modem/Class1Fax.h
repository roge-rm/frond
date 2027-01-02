#pragma once

#include <algorithm>
#include <charconv>
#include <initializer_list>
#include <utility>

#include "FaxModem.h"

namespace frondModem {

// A local Group 3 receiver behind a T.31 Class 1 modem. The guest runs T.30.
class Class1Fax final : public FaxModem {
public:
    explicit Class1Fax(SavePage save) : save(std::move(save)) {}

    bool OffHook() const override { return phase != Phase::idle; }
    bool PageMode() const override { return stream != Stream::none; }

    bool Command(std::string_view command, uint64_t now, std::deque<uint8_t>& output) override {
        if (command == "+FCLASS=1" || command == "+FCLASS=0") {
            Reset();
            enabled = command.back() == '1';
            Reply(output, ok);
            return true;
        }
        if (!enabled) return false;
        if (command == "Z" || command == "&F") {
            Reset();
            return false;
        }
        if (command == "H" || command == "H0") {
            EndCall();
            return false;
        }
        if (command == "+FTM=?" || command == "+FRM=?") {
            Reply(output, "\r\n24,48\r\n");
            Reply(output, ok);
        } else if (command == "+FAA=1" || command == "+FAA=0") {
            Reply(output, ok);
        } else if (command == "A" && phase == Phase::idle && !incoming.empty()) {
            phase = Phase::receiveNegotiate;
            Begin(Stream::hdlc, output);
        } else if (Starts(command, "D")) {
            EndCall();
            const auto number = command.substr(1);
            if (number.find_first_of("0123456789") == number.npos ||
                number.find_first_not_of("0123456789TP-,+ ()") != number.npos) {
                Reply(output, error);
            } else {
                phase = Phase::negotiating;
                pending = Signal::dis;
                readyAt = now + 150'000'000;
            }
        } else if (command == "+FRH=3") {
            if (pending == Signal::none) Reply(output, noCarrier);
            else EmitSignal(output);
        } else if (command == "+FTH=3" && OffHook()) {
            Begin(Stream::hdlc, output);
        } else if (Starts(command, "+FTM=") && (phase == Phase::training || phase == Phase::image) &&
                   Parse(command.substr(5)) == modulation) {
            Begin(phase == Phase::training ? Stream::training : Stream::image, output);
        } else if (Starts(command, "+FRM=") &&
                   (phase == Phase::receiveTraining || phase == Phase::receiveImage) &&
                   Parse(command.substr(5)) == 24) {
            const bool training = phase == Phase::receiveTraining;
            Begin(training ? Stream::receiveTraining : Stream::receiveImage, output);
            rxOffset = 0;
            rxAt = now + 150'000'000;
        } else if (Starts(command, "+FTS=") || Starts(command, "+FRS=")) {
            const auto duration = Parse(command.substr(5));
            if (duration > 255) Reply(output, error);
            else if (!duration) Reply(output, ok);
            else silenceAt = now + uint64_t(duration) * 10'000'000;
        } else if (Starts(command, "+F")) {
            Reply(output, error);
        } else {
            return false;
        }
        return true;
    }

    void Service(uint64_t now, std::deque<uint8_t>& output) override {
        if (enabled && phase == Phase::idle && !incoming.empty() && output.empty()) Ring(now, output);
        if (readyAt && now >= readyAt) EmitSignal(output);
        if (rxAt && now >= rxAt && output.size() < 32) ReceiveChunk(output);
        if (silenceAt && now >= silenceAt) {
            silenceAt = 0;
            Reply(output, ok);
        }
        if (stream == Stream::none) streamUntil = 0;
        else if (!streamUntil || streamProgress) streamUntil = now + 30'000'000'000ull;
        else if (now >= streamUntil) {
            EndCall();
            Reply(output, noCarrier);
        }
        streamProgress = false;
    }

    void PageByte(uint8_t byte, std::deque<uint8_t>& output) override {
        streamProgress = true;
        if (stream == Stream::receiveTraining || stream == Stream::receiveImage) {
            if (byte == 0x11 || byte == 0x13) {
                rxPaused = byte == 0x13;
            } else {
                EndCall();
                Reply(output, ok);
            }
            return;
        }
        if (escaped) {
            escaped = false;
            if (byte == 0x03) {
                Finish(output);
                return;
            }
            if (byte != dle) {
                invalid = true;
                return;
            }
        } else if (byte == dle) {
            escaped = true;
            return;
        }
        const size_t limit = stream == Stream::hdlc ? 255 : maxPageBytes;
        if (buffer.size() < limit) buffer.push_back(byte);
        else invalid = true;
    }

private:
    void ResetClass() override {
        enabled = false;
        EndCall();
    }

    enum class Phase { idle, negotiating, training, image, postPage, disconnect,
                       receiveNegotiate, receiveTraining, receiveConfirm, receiveImage, receivePostPage };
    enum class Stream { none, hdlc, training, image, receiveTraining, receiveImage };
    enum class Signal { none, dis, cfr, mcf, rtn, ftt, dcs, eop, dcn };
    static constexpr auto ok = std::string_view("\r\nOK\r\n");
    static constexpr auto error = std::string_view("\r\nERROR\r\n");
    static constexpr auto noCarrier = std::string_view("\r\nNO CARRIER\r\n");
    static constexpr auto connect = std::string_view("\r\nCONNECT\r\n");
    static constexpr uint8_t dle = 0x10;

    static bool Starts(std::string_view value, std::string_view prefix) {
        return value.substr(0, prefix.size()) == prefix;
    }

    static unsigned Parse(std::string_view value) {
        const auto first = value.find_first_not_of(' ');
        if (first == value.npos) return 256;
        const auto last = value.find_last_not_of(' ');
        value = value.substr(first, last - first + 1);
        unsigned result = 0;
        const auto end = value.data() + value.size();
        const auto parsed = std::from_chars(value.data(), end, result);
        return parsed.ec == std::errc{} && parsed.ptr == end ? result : 256;
    }

    static void Reply(std::deque<uint8_t>& output, std::string_view text) {
        output.insert(output.end(), text.begin(), text.end());
    }

    static void EmitFrame(std::deque<uint8_t>& output, std::initializer_list<uint8_t> frame) {
        Reply(output, connect);
        uint16_t fcs = 0xffff;
        for (const auto byte : frame) {
            SendDataByte(output, byte);
            fcs ^= byte;
            for (unsigned bit = 0; bit < 8; ++bit)
                fcs = uint16_t((fcs >> 1) ^ ((fcs & 1) ? 0x8408 : 0));
        }
        fcs ^= 0xffff;
        SendDataByte(output, uint8_t(fcs));
        SendDataByte(output, uint8_t(fcs >> 8));
        output.push_back(dle);
        output.push_back(0x03);
        Reply(output, ok);
    }

    void EmitSignal(std::deque<uint8_t>& output) {
        readyAt = 0;
        const auto signal = std::exchange(pending, Signal::none);
        switch (signal) {
            // V.27 ter, A4, 1728 pels and one-dimensional standard resolution.
            case Signal::dis: EmitFrame(output, {0xff, 0x13, 0x80, 0x00, 0x06, 0x70}); break;
            case Signal::cfr: EmitFrame(output, {0xff, 0x13, 0x84}); break;
            case Signal::mcf: EmitFrame(output, {0xff, 0x13, 0x8c}); break;
            case Signal::rtn: EmitFrame(output, {0xff, 0x13, 0x4c}); break;
            case Signal::ftt: EmitFrame(output, {0xff, 0x13, 0x44}); break;
            case Signal::dcs: EmitFrame(output, {0xff, 0x13, 0x83, 0x00, 0x02, 0x00}); break;
            case Signal::eop: EmitFrame(output, {0xff, 0x13, 0x2f}); break;
            case Signal::dcn:
                EmitFrame(output, {0xff, 0x13, 0xfb});
                EndCall();
                break;
            case Signal::none: break;
        }
    }

    void ReceiveChunk(std::deque<uint8_t>& output) {
        if (rxPaused) return;
        streamProgress = true;
        const bool training = stream == Stream::receiveTraining;
        const size_t bytes = training ? 450 : incoming.size();
        for (unsigned n = 0; n < 32 && rxOffset < bytes; ++n, ++rxOffset)
            SendDataByte(output, training ? 0 : incoming[rxOffset]);
        if (rxOffset != bytes) return;
        rxAt = 0;
        output.insert(output.end(), {dle, 0x03});
        Reply(output, noCarrier);
        stream = Stream::none;
        if (training) phase = Phase::receiveConfirm;
        else {
            phase = Phase::receivePostPage;
            pending = Signal::eop;
        }
    }

    void EndCall() {
        if (phase >= Phase::receiveNegotiate) incoming.clear();
        phase = Phase::idle;
        stream = Stream::none;
        pending = Signal::none;
        readyAt = silenceAt = streamUntil = rxAt = 0;
        rxPaused = false;
        modulation = 0;
        buffer.clear();
        page.clear();
        escaped = invalid = false;
    }

    void Begin(Stream next, std::deque<uint8_t>& output) {
        stream = next;
        streamUntil = 0;
        buffer.clear();
        escaped = invalid = false;
        Reply(output, connect);
    }

    void Finish(std::deque<uint8_t>& output) {
        const auto finished = std::exchange(stream, Stream::none);
        if (invalid) {
            EndCall();
            Reply(output, error);
            return;
        }
        switch (finished) {
            case Stream::hdlc: FinishFrame(output); return;
            case Stream::training:
                if (buffer.size() >= 100 && std::all_of(buffer.begin(), buffer.end(), [](uint8_t byte) { return !byte; })) {
                    phase = Phase::image;
                    pending = Signal::cfr;
                } else {
                    phase = Phase::negotiating;
                    pending = Signal::ftt;
                }
                break;
            case Stream::image:
                page.swap(buffer);
                phase = Phase::postPage;
                break;
            case Stream::receiveTraining:
            case Stream::receiveImage:
            case Stream::none: return;
        }
        buffer.clear();
        Reply(output, ok);
    }

    void FinishFrame(std::deque<uint8_t>& output) {
        if (buffer.empty()) {
            Reply(output, ok);
            return;
        }
        if (buffer.size() < 3 || buffer[0] != 0xff || (buffer[1] & 0xef) != 0x03) {
            EndCall();
            Reply(output, error);
            return;
        }
        if (!(buffer[1] & 0x10)) {
            Begin(Stream::hdlc, output);
            return;
        }
        switch (buffer[2] & 0xfe) {
            case 0x80: // DIS
                if (phase == Phase::receiveNegotiate) {
                    pending = Signal::dcs;
                    phase = Phase::receiveTraining;
                }
                break;
            case 0x84: // CFR
                if (phase == Phase::receiveConfirm) phase = Phase::receiveImage;
                break;
            case 0x8c: // MCF
                if (phase == Phase::receivePostPage) {
                    const bool saved = save(incoming);
                    incoming.clear();
                    if (!saved) {
                        EndCall();
                        Reply(output, error);
                        return;
                    }
                    pending = Signal::dcn;
                }
                break;
            case 0x82: // DCS
                if (phase != Phase::negotiating || buffer.size() < 6 ||
                    (buffer[4] & 0xc0) || (buffer[5] & 3) ||
                    ((buffer[4] & 0x3c) && (buffer[4] & 0x3c) != 0x04)) {
                    pending = Signal::ftt;
                    break;
                }
                modulation = buffer[4] & 0x04 ? 48 : 24;
                phase = Phase::training;
                break;
            case 0x2e: // EOP
            case 0x4e: // MPS
            case 0x8e: // EOM
                if (phase != Phase::postPage) {
                    EndCall();
                    Reply(output, error);
                    return;
                }
                pending = !page.empty() && save(page) ? Signal::mcf : Signal::rtn;
                if (pending == Signal::rtn) phase = Phase::negotiating;
                else if ((buffer[2] & 0xfe) == 0x4e) phase = Phase::image;
                else if ((buffer[2] & 0xfe) == 0x8e) phase = Phase::negotiating;
                else phase = Phase::disconnect;
                page.clear();
                break;
            case 0xfa: EndCall(); break; // DCN
            default: break;
        }
        buffer.clear();
        Reply(output, ok);
    }

    SavePage save;
    Phase phase = Phase::idle;
    Stream stream = Stream::none;
    Signal pending = Signal::none;
    uint64_t readyAt = 0, silenceAt = 0, streamUntil = 0;
    uint64_t rxAt = 0;
    size_t rxOffset = 0;
    unsigned modulation = 0;
    bool rxPaused = false, streamProgress = false;
    bool enabled = false, escaped = false, invalid = false;
    std::vector<uint8_t> buffer, page;
};

}
