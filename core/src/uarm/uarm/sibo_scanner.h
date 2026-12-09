#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <string_view>
#include <vector>

#include "HostUartPort.h"

namespace sibo {

class WorkaboutScanner {
public:
    bool pending() const { return !output.empty(); }

    void startSsi() {
        *this = {};
        symbol2 = true;
        ssi.packeted = true;
    }

    template <class A> void state(A& a) {
        a.DoVector(input, 257).DoBool(symbol2).DoBool(symbol1Decode).DoBool(symbol1Text)
            .Do8(ssi.prefix).Do8(ssi.suffix1).Do8(ssi.suffix2).Do8(ssi.format).DoBool(ssi.packeted)
            .DoVector(settings, 11);
        std::vector<uint16_t> queued(output.begin(), output.end());
        a.DoVector(queued, 1024);
        a.Require(ssi.format <= 7 && settings.size() == 11 &&
                      std::all_of(queued.begin(), queued.end(), [](uint16_t v) { return v <= hostUartNone; }),
                  "scanner transfer");
        if constexpr (A::loading) output.assign(queued.begin(), queued.end());
    }
    bool usesLegacyText() const { return symbol1Text && !symbol1Decode && !symbol2; }

    void clearTransfer() {
        input.clear();
        output.clear();
        symbol1Decode = false;
    }

    uint_fast16_t read() {
        if (!pending()) return hostUartNone;
        const uint_fast16_t byte = output.front();
        output.pop_front();
        return byte;
    }

    bool scan(std::string_view text, bool rawTty = false) {
        if (!rawTty && symbol2) {
            std::vector<uint8_t> data;
            // The text supplied by the host represents a decoded Code 128 label.
            if (ssi.packeted) data.push_back(3);
            if (ssi.format & 4) data.push_back(ssi.prefix);
            data.insert(data.end(), text.begin(), text.end());
            if (ssi.format & 1) data.push_back(ssi.suffix1);
            if (ssi.format & 2) data.push_back(ssi.suffix2);
            if (ssi.packeted) {
                if (data.size() > 251) return false;
                send(0xf3, data, false);
            } else {
                output.insert(output.end(), data.begin(), data.end());
            }
        } else if (!rawTty && symbol1Decode) {
            if (text.size() > 123) return false;
            send(0x10, {text.begin(), text.end()}, true);
            symbol1Decode = false;
        } else {
            output.insert(output.end(), text.begin(), text.end());
            if (!rawTty && symbol1Text) {
                if (settings[8]) output.push_back(settings[8]);
                if (settings[9]) output.push_back(settings[9]);
            } else {
                output.push_back('\r');
            }
        }
        return true;
    }

    void write(uint8_t byte) {
        input.push_back(byte);
        while (input.size() >= 3) {
            const bool legacy = input[2] == 2 && (input[0] & 0x80);
            const size_t size = legacy ? input[0] & 0x7f : input[0];
            if (size < 4 || input[1] < 0xa0 || (!legacy && input[2] != 4)) {
                input.erase(input.begin());
                continue;
            }
            if (input.size() < size + 2) return;
            const uint16_t check = uint16_t(input[size]) << 8 | input[size + 1];
            if (checksum(input.data(), size) == check)
                command(input[1], {input.begin() + 4, input.begin() + size}, legacy);
            input.erase(input.begin(), input.begin() + size + 2);
        }
    }

private:
    std::vector<uint8_t> input;
    // A break between packets deasserts CTS on the Workabout's scanner interface.
    std::deque<uint_fast16_t> output;
    bool symbol2 = false, symbol1Decode = false, symbol1Text = false;

    struct SsiParameters {
        uint8_t prefix = 0, suffix1 = '\n', suffix2 = '\r', format = 0;
        bool packeted = false;

        void apply(const std::vector<uint8_t>& data) {
            // The first byte is the beep code, followed by parameter/value pairs.
            for (size_t i = 1; i + 1 < data.size(); i += 2) {
                const auto parameter = data[i];
                const auto value = data[i + 1];
                switch (parameter) {
                    case 0x68: suffix1 = value; break;
                    case 0x69: prefix = value; break;
                    case 0x6a: suffix2 = value; break;
                    case 0xeb: format = value & 7; break;
                    case 0xee: packeted = value == 1; break;
                    case 0xf0: case 0xf1: case 0xf2: ++i; break;
                    default: break;
                }
            }
        }
    } ssi;

    static uint16_t checksum(const uint8_t* bytes, size_t size) {
        uint16_t sum = 0;
        for (size_t i = 0; i < size; ++i) sum -= bytes[i];
        return sum;
    }

    void send(uint8_t opcode, const std::vector<uint8_t>& data, bool legacy) {
        std::vector<uint8_t> packet{uint8_t((4 + data.size()) | (legacy ? 0x80 : 0)),
                                    opcode, uint8_t(legacy ? 1 : 0), 0};
        packet.insert(packet.end(), data.begin(), data.end());
        const auto check = checksum(packet.data(), packet.size());
        output.insert(output.end(), packet.begin(), packet.end());
        output.push_back(check >> 8);
        output.push_back(check & 0xff);
        if (legacy) output.push_back(hostUartNone);
    }

    void command(uint8_t opcode, const std::vector<uint8_t>& data, bool legacy) {
        switch (opcode) {
            case 0xd0: case 0xd1:
                break;
            case 0xe0:
                if (!legacy) break;
                symbol2 = false;
                symbol1Decode = false;
                send(0xd0, {}, true);
                send(0xf1, {}, true);
                break;
            case 0xe1: case 0xe3:
                if (!legacy) break;
                if (opcode == 0xe3) {
                    std::copy_n(data.begin(), std::min(data.size(), settings.size()), settings.begin());
                    symbol1Text = true;
                }
                send(0xd0, {}, true);
                break;
            case 0xd2:
                if (legacy) send(0xe2, settings, true);
                break;
            case 0xa3: {
                if (legacy) break;
                symbol2 = true;
                send(0xa4, {'S', 'E', '1', '2', '2', '3', 0}, false);
                break;
            }
            case 0xe4:
                if (legacy) {
                    symbol2 = false;
                    symbol1Decode = true;
                }
                send(0xd0, {}, legacy);
                break;
            case 0xe5: case 0xeb:
                symbol1Decode = false;
                send(0xd0, {}, legacy);
                break;
            case 0xc6:
                if (!legacy) {
                    symbol2 = true;
                    ssi.apply(data);
                    send(0xd0, {}, false);
                }
                break;
            case 0xc8:
                if (!legacy) {
                    symbol2 = true;
                    ssi = {};
                    send(0xd0, {}, false);
                }
                break;
            case 0xe9: case 0xea:
                if (!legacy) send(0xd0, {}, false);
                break;
            default:
                break;
        }
    }

    std::vector<uint8_t> settings = {4, 0x3f, 1, 0x15, 6, 0x0e, 0, 0x80, '\r', '\n', 0};
};

}
