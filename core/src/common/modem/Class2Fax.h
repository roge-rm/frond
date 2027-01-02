#pragma once

#include <utility>

#include "FaxModem.h"

namespace frondModem {

class Class2Fax final : public FaxModem {
public:
    explicit Class2Fax(SavePage save) : save(std::move(save)) {}

    bool OffHook() const override { return phase != Phase::idle || replyAt; }
    bool PageMode() const override { return phase == Phase::page || phase == Phase::receiving; }

    // Hayes has already echoed and stripped the AT prefix.
    bool Command(std::string_view command, uint64_t now, std::deque<uint8_t>& output) override {
        const auto reply = [&](std::string_view response) {
            output.insert(output.end(), response.begin(), response.end());
        };
        if (command == "+FCLASS=2" || command == "+FCLASS=0") {
            Reset();
            enabled = command.back() == '2';
            reply(ok);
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
        // Stock advertises capabilities which include our one-dimensional fallback.
        if (command == "+FBOR=1" || command == "+FDCC=1,3,0,2,0,2,0,0" ||
            command == "+FPHCTO=200" || command == "+FAA=1" ||
            command == "+FCR=1" || command == "+FSPL=1" ||
            (Starts(command, "+FDCC=") && command.substr(6).find_first_not_of("0123456789,") == command.npos) ||
            (Starts(command, "+FLID=\"") && command.size() >= 8 && command.back() == '"')) {
            reply(ok);
        } else if (command == "A" && phase == Phase::idle && !incoming.empty()) {
            phase = Phase::receiveReady;
            reply("\r\n+FCON\r\n+FTSI: \"Frond\"\r\n+FDCS: ");
            reply(parameters);
            reply(ok);
        } else if (command == "+FDR" && phase == Phase::receiveReady) {
            phase = Phase::receiving;
            reply("\r\nCONNECT\r\n");
        } else if (command == "+FDR" && phase == Phase::receiveDone) {
            const bool saved = save(incoming);
            incoming.clear();
            EndCall();
            reply(saved ? "\r\n+FHNG:0\r\n" : "\r\n+FHNG:90\r\n");
            Schedule(Reply::ok, now);
        } else if (command == "+FK" && OffHook()) {
            EndCall();
            reply(ok);
        } else if (Starts(command, "D")) {
            EndCall();
            const auto number = command.substr(1);
            if (number.find_first_of("0123456789") == number.npos ||
                number.find_first_not_of("0123456789TP-,+ ()") != number.npos) {
                reply(error);
            } else {
                phase = Phase::connected;
                reply("\r\n+FCON\r\n+FCSI: \"Frond\"\r\n");
                reply("+FDIS: ");
                reply(parameters);
                reply(ok);
            }
        } else if (command == "+FDT" && phase == Phase::connected) {
            phase = Phase::page;
            reply("\r\n");
            reply("+FDCS: ");
            reply(parameters);
            reply("CONNECT\r\n");
            // Let the guest consume CONNECT and enter its page sender before resuming data.
            Schedule(Reply::xon, now);
        } else if ((command == "+FET=0" || command == "+FET=2") && phase == Phase::pageReady) {
            if (invalid || page.empty() || !save(page)) {
                EndCall();
                reply("\r\nERROR\r\n+FHNG: 50\r\n");
            } else if (command.back() == '2') {
                EndCall();
                reply("\r\n+FPTS:1\r\n");
                Schedule(Reply::hangup, now);
            } else {
                EndCall();
                phase = Phase::connected;
                reply("\r\n+FPTS:1\r\n");
                Schedule(Reply::ok, now);
            }
        } else if (Starts(command, "+F")) {
            reply(error);
        } else {
            return false;
        }
        return true;
    }

    void Service(uint64_t now, std::deque<uint8_t>& output) override {
        if (enabled && phase == Phase::idle && !incoming.empty() && output.empty()) Ring(now, output);
        if (phase == Phase::receiving && receiveStarted && output.size() < 32) {
            for (unsigned n = 0; n < 32 && receiveOffset < incoming.size(); ++n)
                SendDataByte(output, incoming[receiveOffset++]);
            if (receiveOffset == incoming.size()) {
                output.insert(output.end(), {dle, 0x03});
                constexpr auto complete = std::string_view("\r\n+FPTS:1\r\n+FET:2\r\nOK\r\n");
                output.insert(output.end(), complete.begin(), complete.end());
                phase = Phase::receiveDone;
            }
        }
        if (!replyAt || now < replyAt) return;
        replyAt = 0;
        switch (pendingReply) {
            case Reply::xon: output.push_back(0x11); break;
            case Reply::hangup: {
                constexpr auto hangup = std::string_view("\r\n+FHNG:0\r\n");
                output.insert(output.end(), hangup.begin(), hangup.end());
                Schedule(Reply::ok, now);
                break;
            }
            case Reply::ok: output.insert(output.end(), ok.begin(), ok.end()); break;
        }
    }

    void PageByte(uint8_t byte, std::deque<uint8_t>& output) override {
        if (phase == Phase::receiving) {
            if (byte == 0x12 || byte == 0x11) receiveStarted = true;
            else if (byte == 0x13) receiveStarted = false;
            else if (byte == 0x18) {
                EndCall();
                output.insert(output.end(), ok.begin(), ok.end());
            }
            return;
        }
        if (escaped) {
            escaped = false;
            if (byte == 0x03) {
                phase = Phase::pageReady;
                output.insert(output.end(), ok.begin(), ok.end());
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
        if (page.size() == maxPageBytes) invalid = true;
        else page.push_back(byte);
    }

private:
    void ResetClass() override {
        enabled = false;
        EndCall();
    }

    enum class Phase { idle, connected, page, pageReady, receiveReady, receiving, receiveDone };
    enum class Reply { xon, hangup, ok };
    static constexpr auto ok = std::string_view("\r\nOK\r\n");
    static constexpr auto error = std::string_view("\r\nERROR\r\n");
    // Group 3, standard vertical resolution, 9600 bit/s and one-dimensional 1728-pel rows.
    static constexpr auto parameters = std::string_view("0,3,0,2,0,0,0,0\r\n");
    static constexpr uint8_t dle = 0x10;

    static bool Starts(std::string_view value, std::string_view prefix) {
        return value.substr(0, prefix.size()) == prefix;
    }

    void Schedule(Reply reply, uint64_t now) {
        pendingReply = reply;
        replyAt = now + 150'000'000;
    }

    void EndCall() {
        if (phase == Phase::receiveReady || phase == Phase::receiving || phase == Phase::receiveDone)
            incoming.clear();
        phase = Phase::idle;
        receiveStarted = false;
        receiveOffset = 0;
        replyAt = 0;
        page.clear();
        escaped = invalid = false;
    }

    SavePage save;
    Phase phase = Phase::idle;
    Reply pendingReply = Reply::xon;
    uint64_t replyAt = 0;
    bool enabled = false, escaped = false, invalid = false, receiveStarted = false;
    size_t receiveOffset = 0;
    std::vector<uint8_t> page;
};

}  // namespace frondModem
