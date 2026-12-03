#include "Cmux.h"

#include <utility>

namespace frondRadio {

uint8_t Cmux::AdvanceFcs(uint8_t fcs, uint8_t byte) {
    fcs ^= byte;
    for (unsigned bit = 0; bit < 8; ++bit) {
        fcs = (fcs >> 1) ^ ((fcs & 1) ? 0xe0 : 0);
    }
    return fcs;
}

void Cmux::Reset() {
    stage = Stage::Flag;
    frame.payload.clear();
}

std::optional<CmuxFrame> Cmux::Receive(uint8_t byte) {
    switch (stage) {
        case Stage::Flag:
            if (byte == flag) stage = Stage::Address;
            return {};
        case Stage::Address:
            if (byte == flag) return {};
            if (!(byte & 1)) {
                Reset();
                return {};
            }
            frame.address = byte;
            frame.payload.clear();
            fcs = AdvanceFcs(0xff, byte);
            stage = Stage::Control;
            return {};
        case Stage::Control:
            frame.control = byte;
            fcs = AdvanceFcs(fcs, byte);
            stage = Stage::Length;
            return {};
        case Stage::Length:
            length = byte >> 1;
            fcs = AdvanceFcs(fcs, byte);
            if (!(byte & 1)) {
                stage = Stage::LongLength;
                return {};
            }
            break;
        case Stage::LongLength:
            length |= static_cast<unsigned>(byte) << 7;
            fcs = AdvanceFcs(fcs, byte);
            break;
        case Stage::Body:
            if (frame.payload.size() < length) {
                frame.payload.push_back(byte);
                if (frame.Type() != uih) fcs = AdvanceFcs(fcs, byte);
            } else {
                receivedFcs = byte;
                stage = Stage::End;
            }
            return {};
        case Stage::End:
            stage = byte == flag ? Stage::Address : Stage::Flag;
            if (byte == flag && AdvanceFcs(fcs, receivedFcs) == 0xcf)
                return std::move(frame);
            return {};
    }
    stage = length > maximumPayload ? Stage::Flag : Stage::Body;
    return {};
}

std::vector<uint8_t> Cmux::Encode(uint8_t address, uint8_t control, const uint8_t* payload, size_t size) {
    if (size > 32767) return {};

    std::vector<uint8_t> bytes{flag, address, control};
    if (size < 128) {
        bytes.push_back(static_cast<uint8_t>((size << 1) | 1));
    } else {
        bytes.push_back(static_cast<uint8_t>((size & 127) << 1));
        bytes.push_back(static_cast<uint8_t>(size >> 7));
    }
    uint8_t fcs = 0xff;
    for (size_t i = 1; i < bytes.size(); ++i) fcs = AdvanceFcs(fcs, bytes[i]);
    if ((control & ~0x10) != uih)
        for (size_t i = 0; i < size; ++i) fcs = AdvanceFcs(fcs, payload[i]);
    if (size) bytes.insert(bytes.end(), payload, payload + size);
    bytes.push_back(0xff - fcs);
    bytes.push_back(flag);
    return bytes;
}

}
