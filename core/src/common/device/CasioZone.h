#ifndef FROND_CASIO_ZONE_H
#define FROND_CASIO_ZONE_H

#include "CasioWil.h"
#include "../sync/PocketOutlookRecord.h"

namespace frondDevice::casio {

// Read HKLM\Time\TimeZoneInformation through PC Connect before opening the calendar.
// Registry calls return a status code. A zero result means success.
inline Error readZone(Store& store, std::string& zone) {
    zone.clear();
    const auto get = [](const Bytes& b, size_t i) {
        return uint32_t(b[i]) << 24 | uint32_t(b[i+1]) << 16 | uint32_t(b[i+2]) << 8 | b[i+3];
    };
    const auto key = [](Bytes& b, const std::string& name) {
        b.insert(b.end(), {0, 0, 0, 1, 0, uint8_t(2 * name.size() + 2)});
        for (uint8_t c : name) b.insert(b.end(), {0, c});
        b.insert(b.end(), {0, 0});
    };
    const auto status = [&](const Bytes& b) -> Error {
        if (b.size() < 18) return {ErrorCode::badData};
        const int32_t code = int32_t(get(b, 10));
        if (code) return {code == 2 ? ErrorCode::notFound : ErrorCode::failed, {}, code};
        return {};
    };

    Bytes body{0x80, 0, 0, 2}, reply;
    key(body, "Time");
    auto error = store.call(0x326, body, reply);
    if (!error.ok()) return error;
    if (!(error = status(reply)).ok()) return error;
    if (reply.size() != 22 || !get(reply, 18)) return {ErrorCode::badData};
    const Bytes handle(reply.begin() + 18, reply.end());

    body = handle;
    key(body, "TimeZoneInformation");
    // Ask for the type, value and length, with room for one TIME_ZONE_INFORMATION.
    body.insert(body.end(), {0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 172});
    error = store.call(0x328, body, reply);
    if (!error.ok()) return error;
    Bytes closed;
    error = store.call(0x320, handle, closed);
    if (!error.ok()) return error;
    if (!(error = status(closed)).ok()) return error;
    if (!(error = status(reply)).ok()) return error;
    if (reply.size() != 26 + 172 || get(reply, 18) != 3 || get(reply, 22) != 172) return {ErrorCode::badData};
    auto data = frondSync::AirSyncBase64(Bytes(reply.begin() + 26, reply.end()));
    if (!frondSync::RraZone(data)) return {ErrorCode::badData};
    zone = std::move(data);
    return {};
}

}  // namespace frondDevice::casio

#endif
