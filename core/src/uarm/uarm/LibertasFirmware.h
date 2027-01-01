#ifndef FROND_LIBERTAS_FIRMWARE_H
#define FROND_LIBERTAS_FIRMWARE_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>
#include "LibertasSecurity.h"

namespace libertas {
inline uint16_t le16(const std::vector<uint8_t>& b, size_t at) {
    return at + 1 < b.size() ? uint16_t(b[at]) | uint16_t(b[at + 1]) << 8 : 0;
}
inline uint32_t le32(const std::vector<uint8_t>& bytes, size_t at) {
    return le16(bytes, at) | (uint32_t(le16(bytes, at + 2)) << 16);
}
inline void put16(std::vector<uint8_t>& b, size_t at, uint16_t value) {
    if (at + 1 >= b.size()) b.resize(at + 2);
    b[at] = value;
    b[at + 1] = value >> 8;
}
inline constexpr uint8_t mac[] = {0x02, 0x46, 0x72, 0x6f, 0x6e, 0x64};

// The 8305's firmware takes a scan of fixed fields instead of TLVs: BSS type at 10, BSSID at 11, SSID at 17 (32 bytes,
// zero for any) and up to 14 channels at 52. The reply has a signal byte per network from 14, the records' size at 30, their count at 32
// and the records from 33, without the signal byte the later firmware puts in each.
inline bool FixedScanMatches(const std::vector<uint8_t>& command) {
    if (command.size() < 66 || command[10] == 2) return false;
    bool anyZero = true, anyBroadcast = true, ours = true, channel = false;
    for (unsigned i = 0; i < 6; ++i) {
        anyZero &= command[11 + i] == 0;
        anyBroadcast &= command[11 + i] == 255;
        ours &= command[11 + i] == (i == 5 ? Bssid() : mac[i]);
    }
    const uint8_t ssid[32] = {'F', 'r', 'o', 'n', 'd'};
    const bool named = command[17] != 0;
    for (unsigned i = 0; i < 14; ++i) channel |= command[52 + i] == Lab().channel;
    return (anyZero || anyBroadcast || ours) && channel && (!named || !std::memcmp(command.data() + 17, ssid, 32));
}

// Association uses firmware TLVs after BSSID, capability, listen and beacon intervals and DTIM.
inline std::vector<uint8_t> Association(const std::vector<uint8_t>& command) {
    std::vector<uint8_t> ies;
    for (size_t pos = 21; pos + 4 <= command.size();) {
        const auto id = le16(command, pos), length = le16(command, pos + 2);
        pos += 4;
        if (length > command.size() - pos) return {};
        if ((id == 0xdd || id == 0x30) && length <= 255) {
            ies.push_back(id);
            ies.push_back(length);
            ies.insert(ies.end(), command.begin() + pos, command.begin() + pos + length);
        }
        pos += length;
    }
    return ies;
}

inline bool Keys(Security& security, const std::vector<uint8_t>& command) {
    // Check the entire key set before applying any part of it.
    if (command.size() <= 10) return false;
    for (size_t pos = 10; pos < command.size();) {
        const auto length = le16(command, pos + 2);
        if (le16(command, pos) != 0x100 || length < 6 || pos + 4 + length > command.size()) return false;
        const auto type = le16(command, pos + 4), flags = le16(command, pos + 6), size = le16(command, pos + 8);
        if (flags != 1 && flags != 2 && flags != 5 && flags != 6) return false;
        if (type != 1 && type != 2) return false;
        if (size != (type == 1 ? 32 : 16) && (size || (flags & 4))) return false;
        if (length != 6 + size && length != 38) return false;
        pos += 4 + length;
    }
    for (size_t pos = 10; pos < command.size();) {
        const auto length = le16(command, pos + 2), flags = le16(command, pos + 6);
        const auto size = le16(command, pos + 8);
        if (flags & 4) security.Install(flags & 1, command.data() + pos + 10, size);
        else security.Install(flags & 1, nullptr, 0);
        pos += 4 + length;
    }
    return true;
}

inline std::vector<uint8_t> Reply(const std::vector<uint8_t>& command, bool wireless,
                                  bool& associated, bool sd8686 = false, bool fixedScan = false,
                                  Security* security = nullptr) {
    const auto id = le16(command, 0);
    Lab().Trace("Libertas command", id);
    wireless = wireless && Lab().online && !Lab().sleep;
    std::vector<uint8_t> response = command;
    put16(response, 0, id | 0x8000);
    put16(response, 6, 0);
    if (id == 3) {
        response.resize(46);
        std::fill(response.begin() + 8, response.end(), 0);
        put16(response, 8, 1);
        put16(response, 10, 4);
        put16(response, 12, 16);
        put16(response, 14, 32);
        std::copy(mac, mac + 6, response.begin() + 16);
        put16(response, 22, 0x1000);
        put16(response, 24, 1);
        response[26] = sd8686 ? 3 : 102;
        response[27] = sd8686 ? 70 : 0;
        response[28] = sd8686 ? 9 : 4;
        response[29] = sd8686 ? 23 : 0;
        put16(response, 42, 0x303);
    } else if (id == 6) {
        bool matches = wireless && command.size() >= 15 && command[8] != 2;
        if (fixedScan) {
            matches = wireless && FixedScanMatches(command);
        } else if (command.size() >= 15) {
            bool anyZero = true, anyBroadcast = true;
            for (unsigned i = 0; i < 6; ++i) {
                anyZero &= command[9 + i] == 0;
                anyBroadcast &= command[9 + i] == 255;
            }
            if (!anyZero && !anyBroadcast) {
                for (unsigned i = 0; i < 6; ++i)
                    matches &= command[9 + i] == (i == 5 ? Bssid() : mac[i]);
            }
            for (size_t at = 15; at + 4 <= command.size();) {
                const auto type = le16(command, at), length = le16(command, at + 2);
                at += 4;
                if (length > command.size() - at) {
                    matches = false;
                    break;
                }
                if (type == 0 && length)
                    matches &= length == 5 && !std::memcmp(command.data() + at, "Frond", 5);
                if (type == 0x101 && length) {
                    bool channel = false;
                    for (size_t i = 0; i + 7 <= length; i += 7) channel |= command[at + i + 1] == Lab().channel;
                    matches &= channel && length % 7 == 0;
                }
                at += length;
            }
        }
        std::vector<uint8_t> desc(21, 0);
        std::copy(mac, mac + 6, desc.begin() + 2);
        desc[7] = Bssid();
        desc[8] = Lab().signal == -40 ? 35 : -Lab().signal;
        put16(desc, 17, 100);
        put16(desc, 19, 1);
        const uint8_t ies[] = {0, 5,    'F',  'r',  'o',  'n', 'd', 1,
                               4, 0x82, 0x84, 0x8b, 0x96, 3,   1,   Lab().channel};
        desc.insert(desc.end(), ies, ies + sizeof(ies));
        if (security && security->Protected()) {
            put16(desc, 19, 0x11);
            const auto elements = security->Elements();
            desc.insert(desc.end(), elements.begin(), elements.end());
        }
        put16(desc, 0, desc.size() - 2);
        if (fixedScan) {
            desc.erase(desc.begin() + 8);
            put16(desc, 0, desc.size() - 2);
            response.assign(command.begin(), command.begin() + 8);
            put16(response, 0, 0x8006);
            put16(response, 6, 0);
            response.resize(33);
            response[14] = Lab().signal == -40 ? 35 : -Lab().signal;
            put16(response, 30, matches ? desc.size() : 0);
            response[32] = matches ? 1 : 0;
            if (matches) response.insert(response.end(), desc.begin(), desc.end());
            put16(response, 2, response.size());
            return response;
        }
        response.resize(11);
        put16(response, 8, matches ? desc.size() : 0);
        response[10] = matches ? 1 : 0;
        if (matches) response.insert(response.end(), desc.begin(), desc.end());
        if (sd8686 && matches) {
            // Firmware 9 appends the TSF table as a TLV after the scan records.
            const uint8_t tsf[] = {0x13, 0x01, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0};
            response.insert(response.end(), tsf, tsf + sizeof(tsf));
        }
    } else if (security && security->Wep() && id == 0x13) {
        // SET_WEP supplies four types and four 16-byte slots. This AP uses WEP40 at index zero.
        const auto action = le16(command, 8);
        if (action == 4) security->WepKey(false);
        else if (action == 2 && command.size() == 80 && le16(command, 10) < 4)
            security->WepKey(!le16(command, 10) && command[12] == 1 &&
                             std::equal(Lab().wepKey.begin(), Lab().wepKey.end(), command.begin() + 16));
        else put16(response, 6, 1);
    } else if (security && security->Protected() && id == 0x2f) {
        if (le16(command, 8) == 1) security->Enable(le16(command, 10) != 0);
    } else if (security && security->Protected() && id == 0x5e) {
        if (le16(command, 8) == 1 && !Keys(*security, command)) put16(response, 6, 1);
    } else if (id == 0x4d) {
        response.resize(16);
        std::copy(mac, mac + 6, response.begin() + 10);
    } else if (id == 0x12 || id == 0x50) {
        response.resize(14);
        std::fill(response.begin() + 8, response.end(), 0);
        put16(response, 0, 0x8012);
        if (wireless && (!security || security->Join(Association(command)))) {
            put16(response, 12, 1);
            associated = true;
        } else {
            // Out of range the join times out: status 2 is the pre-v9 firmware's
            // "timer expired waiting for the AP".
            put16(response, 10, 2);
            associated = false;
        }
        if (fixedScan) put16(response, 14, 0);  // no IEs from the access point
    } else if (id == 0x1d && fixedScan && le16(command, 8) == 0) {
        put16(response, 10, Lab().channel);  // the channel in use
    }
    if (id == 0x24 || id == 0x26) {
        if (security) security->Disconnect();
        associated = false;
    }
    put16(response, 2, response.size());
    return response;
}

// The 8305's noise floor is a gain code: its driver takes -(24 + 4 * (31 - code)) dBm, so 14 is -92.
constexpr uint8_t noise8305 = 14;

// RxPD followed by a length-framed 802.3 packet with its LLC/SNAP header.
inline std::vector<uint8_t> ReceiveFrame(const std::vector<uint8_t>& frame, uint8_t noise = 4) {
    std::vector<uint8_t> packet(20, 0);
    put16(packet, 0, 1);
    packet[2] = std::max(0, 90 + Lab().signal);
    packet[6] = noise;
    put16(packet, 4, frame.size() + 8);
    put16(packet, 8, packet.size());
    packet.insert(packet.end(), frame.begin(), frame.begin() + 12);
    const auto length = frame.size() - 6;
    packet.push_back(length >> 8);
    packet.push_back(length);
    constexpr uint8_t llc[] = {0xaa, 0xaa, 3, 0, 0, 0};
    packet.insert(packet.end(), llc, llc + sizeof(llc));
    packet.insert(packet.end(), frame.begin() + 12, frame.end());
    return packet;
}

}  // namespace libertas
#endif
