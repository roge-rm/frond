#ifndef FROND_CASIO_WIL_H
#define FROND_CASIO_WIL_H

#include "DeviceError.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <vector>

namespace frondDevice::casio {

using Bytes = std::vector<uint8_t>;
// CE property IDs and native little-endian values. Strings include the final UTF-16 zero.
using Props = std::map<uint32_t, Bytes>;

struct Store {
    std::function<Error(uint16_t, const Bytes&, Bytes&)> call;
    uint32_t handle{};

    Error open(uint32_t db) {
        if (handle || db > 3) return {ErrorCode::badData};
        Bytes reply;
        auto e = request(0x102, words({0, db, 0}), reply, 18);
        if (e.ok()) handle = get(reply, 10);
        return e;
    }

    Error close() {
        if (!handle) return {};
        Bytes reply;
        auto e = request(0x103, words({handle}), reply, 18);
        handle = 0;
        return e;
    }

    Error info(uint32_t& count) {
        Bytes reply;
        auto e = request(0x104, words({handle}), reply, 30);
        if (e.ok()) count = get(reply, 26);
        return e;
    }

    // Modes 0 through 3 select first, zero-based index, next or record ID.
    Error seek(uint32_t mode, uint32_t value, uint32_t& id) {
        if (mode > 3 || (mode == 1 && value > 65535)) return {ErrorCode::badData};
        Bytes reply;
        auto e = request(0x105, words({handle, mode, value}), reply, 30);
        if (e.ok()) id = get(reply, 10);
        return e;
    }

    // An unfiltered read advances to the next record. The last word is the native buffer size.
    Error read(uint32_t& id, Props& props) {
        Bytes reply;
        auto e = request(0x106, words({handle, 0, 0}), reply, 0);
        if (!e.ok()) return e;
        if (reply.size() < 26) return {ErrorCode::badData};
        Props result;
        size_t pos = 22, end = reply.size() - 4;
        for (auto n = get(reply, 18); n; --n) {
            if (end - pos < 12) return {ErrorCode::badData};
            auto tag = get(reply, pos);
            if (get(reply, pos + 8)) return {ErrorCode::badData};
            pos += 12;
            Bytes value;
            if (!decode(reply, pos, end, uint16_t(tag), value) ||
                !result.emplace(tag, std::move(value)).second) return {ErrorCode::badData};
        }
        if (pos != end) return {ErrorCode::badData};
        id = get(reply, 10);
        props = std::move(result);
        return {};
    }

    // A zero ID adds a record. The device preserves properties absent from a patch.
    bool prepare(uint32_t id, const Props& props, const std::vector<uint32_t>& removed, Bytes& body) const {
        // PC Connect unpacks up to 64 properties into a fixed array.
        if (props.size() > 64 || removed.size() > 64 - props.size() || (props.empty() && removed.empty()))
            return false;
        body = words({handle, id, uint32_t(props.size() + removed.size())});
        for (const auto& [tag, value] : props) {
            if (!encode(body, tag, value, false)) return false;
        }
        for (auto tag : removed) {
            if (props.count(tag) || !encode(body, tag, {}, true)) return false;
        }
        return body.size() <= 4096;
    }

    Error write(uint32_t& id, const Bytes& body) {
        Bytes reply;
        auto e = request(0x107, body, reply, 18);
        if (e.ok()) id = get(reply, 10);
        return e;
    }

    Error remove(uint32_t id) {
        if (!id) return {ErrorCode::badData};
        Bytes reply;
        return request(0x108, words({handle, id}), reply, 18);
    }

   private:
    static uint32_t get(const Bytes& b, size_t i) {
        return uint32_t(b[i]) << 24 | uint32_t(b[i + 1]) << 16 | uint32_t(b[i + 2]) << 8 | b[i + 3];
    }
    static void put(Bytes& b, uint32_t n) {
        b.push_back(n >> 24);
        b.push_back(n >> 16);
        b.push_back(n >> 8);
        b.push_back(n);
    }
    static Bytes words(std::initializer_list<uint32_t> values) {
        Bytes result;
        for (auto n : values) put(result, n);
        return result;
    }

    Error request(uint16_t cmd, const Bytes& body, Bytes& reply, size_t expected) {
        if (!handle && cmd != 0x102) return {ErrorCode::badData};
        auto e = call(cmd, body, reply);
        if (!e.ok()) return e;
        if (reply.size() < 18) return {ErrorCode::badData};
        auto result = get(reply, 10);
        if (!result || result == 0xffffffffu) {
            int32_t native = int32_t(get(reply, 14));
            return {native == 25 || native == 259 ? ErrorCode::notFound : ErrorCode::failed, {}, native};
        }
        if (expected && reply.size() != expected) return {ErrorCode::badData};
        return {};
    }

    // Integer values occupy one wire word. FILETIME sends its low word first.
    static size_t width(uint16_t type) {
        switch (type) {
            case 2: case 18: return 2;
            case 3: case 11: case 19: return 4;
            case 5: case 64: return 8;
            default: return 0;
        }
    }
    static bool decode(const Bytes& b, size_t& pos, size_t end, uint16_t type, Bytes& value) {
        if (type == 31) {
            if (pos == end) return false;
            auto present = b[pos++];
            if (!present) return true;
            if (present != 1 || end - pos < 2) return false;
            size_t size = unsigned(b[pos]) * 256 + b[pos + 1];
            pos += 2;
            if (size < 2 || size % 2 || size > end - pos) return false;
            for (size_t i = 0; i < size; i += 2) {
                if ((!b[pos] && !b[pos + 1]) != (i + 2 == size)) return false;
                value.push_back(b[pos + 1]);
                value.push_back(b[pos]);
                pos += 2;
            }
        } else if (type == 65) {
            if (end - pos < 4) return false;
            auto size = get(b, pos);
            pos += 4;
            if (size > end - pos) return false;
            value.assign(b.begin() + pos, b.begin() + pos + size);
            pos += size;
        } else {
            size_t size = width(type);
            size_t wire = std::max<size_t>(4, size);
            if (!size || wire > end - pos) return false;
            for (size_t i = 0; i < size; ++i)
                value.push_back(b[pos + (type == 64 ? i ^ 3 : wire - 1 - i)]);
            pos += wire;
        }
        return true;
    }

    static bool encode(Bytes& b, uint32_t tag, const Bytes& value, bool erase) {
        if (value.size() > 4096) return false;
        put(b, tag);
        put(b, 0);
        put(b, erase ? 0x200 : 0);
        uint16_t type = uint16_t(tag);
        if (type == 31) {
            b.push_back(value.empty() ? 0 : 1);
            if (value.empty()) return true;
            if (value.size() % 2) return false;
            b.push_back(value.size() >> 8);
            b.push_back(value.size());
            for (size_t i = 0; i < value.size(); i += 2) {
                if ((!value[i] && !value[i + 1]) != (i + 2 == value.size())) return false;
                b.push_back(value[i + 1]);
                b.push_back(value[i]);
            }
        } else if (type == 65) {
            put(b, uint32_t(value.size()));
            b.insert(b.end(), value.begin(), value.end());
        } else {
            auto size = width(type);
            if (!size || (!erase && size != value.size())) return false;
            if (erase) b.insert(b.end(), std::max<size_t>(4, size), 0);
            else if (type == 64) {
                for (size_t i = 0; i < size; ++i) b.push_back(value[i ^ 3]);
            } else {
                if (size == 2) b.insert(b.end(), 2, type == 2 && value[1] >= 128 ? 255 : 0);
                b.insert(b.end(), value.rbegin(), value.rend());
            }
        }
        return true;
    }
};

}  // namespace frondDevice::casio

#endif
