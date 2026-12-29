#include "RapiListener.h"

#include <algorithm>
#include <codecvt>
#include <locale>
#include <vector>

#include "device/WindowsMobileDevice.h"
#include "sync/vendor/arduinojson/ArduinoJson.h"

namespace frondSync {
namespace {

using ArduinoJson::deserializeJson;
using ArduinoJson::DynamicJsonDocument;
using ArduinoJson::JsonDocument;
using ArduinoJson::JsonObject;
using ArduinoJson::JsonString;
using ArduinoJson::JsonVariantConst;
using ArduinoJson::serializeJson;

using Bytes = std::vector<uint8_t>;
using Wide = std::vector<uint16_t>;
constexpr std::string_view digits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr auto tooLarge = "File exceeds the 16 MiB payload limit.";

std::string Encode(const Bytes& data) {
    std::string out;
    out.reserve((data.size() + 2) / 3 * 4);
    for (size_t i = 0; i < data.size(); i += 3) {
        uint32_t bits = uint32_t(data[i]) << 16;
        if (i + 1 < data.size()) bits |= uint32_t(data[i + 1]) << 8;
        if (i + 2 < data.size()) bits |= data[i + 2];
        out += digits[bits >> 18];
        out += digits[(bits >> 12) & 63];
        out += i + 1 < data.size() ? digits[(bits >> 6) & 63] : '=';
        out += i + 2 < data.size() ? digits[bits & 63] : '=';
    }
    return out;
}

const char* Decode(std::string_view text, Bytes& data) {
    constexpr auto invalid = "Invalid base64 data.";
    if (text.size() % 4) return invalid;
    const auto end = text.find('=');
    const auto count = end == text.npos ? text.size() : end;
    const size_t padding = text.size() - count;
    if (padding > 2 || text.find_first_not_of('=', count) != text.npos) return invalid;
    const auto size = text.size() / 4 * 3 - padding;
    if (size > rapiPayloadLimit) return tooLarge;
    data.reserve(size);
    uint32_t bits = 0;
    unsigned available = 0;
    for (char c : text.substr(0, count)) {
        const auto value = digits.find(c);
        if (value == digits.npos) return invalid;
        bits = bits << 6 | uint32_t(value);
        available += 6;
        if (available >= 8) {
            available -= 8;
            data.push_back(uint8_t(bits >> available));
        }
    }
    return (bits & ((1u << available) - 1)) ? invalid : nullptr;
}

bool JsonSpace(char c) { return c == ' ' || c == '\t' || c == '\r'; }

bool JsonDigit(char c) { return c >= '0' && c <= '9'; }

bool JsonNumber(std::string_view line, size_t& i) {
    const auto is = [&](char c) { return i < line.size() && line[i] == c; };
    const auto digits = [&] {
        const auto first = i;
        while (i < line.size() && JsonDigit(line[i])) ++i;
        return i != first;
    };
    if (is('-')) ++i;
    if (is('0')) ++i;
    else if (!digits()) return false;
    if (is('.')) {
        ++i;
        if (!digits()) return false;
    }
    if (is('e') || is('E')) {
        ++i;
        if (is('+') || is('-')) ++i;
        if (!digits()) return false;
    }
    return i == line.size() || JsonSpace(line[i]) || line[i] == ',' || line[i] == ']' || line[i] == '}';
}

bool JsonSyntax(std::string_view line, size_t& slots) {
    // ArduinoJson also accepts single quotes and bare keys.
    if (line.empty() || line.front() != '{') return false;
    unsigned depth = 0;
    bool quoted = false, escaped = false;
    char previous = 0;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (quoted) {
            if (uint8_t(c) < 0x20) return false;
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') quoted = false;
        } else {
            if (JsonSpace(c)) continue;
            if (!depth && previous) return false;
            if (c == ':' || c == ',' || c == '[') ++slots;
            if (c == '{' || c == '[') ++depth;
            else if (c == '}' || c == ']') --depth;
            if (c == '\'' || c == '+' || c == '.' || uint8_t(c) < 0x20 || (c == ':' && previous != '"')) return false;
            if (c == '"') quoted = true;
            if (c == '-' || JsonDigit(c)) {
                if (!JsonNumber(line, i)) return false;
                --i;
            }
        }
        previous = c;
    }
    return !depth && !quoted;
}

bool ReadWide(JsonVariantConst value, Wide& out, bool allowEmpty) {
    const auto str = value.as<JsonString>();
    if (str.isNull() || (!allowEmpty && !str.size()) || str.size() > 4096) return false;
    const auto* end = str.c_str() + str.size();
    if (std::find(str.c_str(), end, '\0') != end) return false;
    std::wstring_convert<std::codecvt_utf8_utf16<char16_t>, char16_t> convert;
    try {
        const auto wide = convert.from_bytes(str.c_str(), end);
        if (convert.converted() != str.size()) return false;
        out.assign(wide.begin(), wide.end());
        out.push_back(0);
        return true;
    } catch (const std::range_error&) {
        return false;
    }
}

enum class Operation { put, get, exec, remove, rename, mkdir };

struct Result {
    const char* kind = nullptr;
    const char* message = nullptr;
    uint32_t code = 0;
    bool keepConnection = false;
    std::string detail{};
};

constexpr uint32_t notFound = 2, accessDenied = 5, generalFailure = 31, diskFull = 112, alreadyExists = 183;

Result GuestError(FrondRapi* client, uint32_t code) {
    if (!FrondRapiConnected(client)) return {"disconnected", "ActiveSync disconnected."};
    if (!code) code = generalFailure;
    return {"guest", code == notFound ? "File not found." : "Windows Mobile call failed.", code};
}

// The adapter's own refusals as the Win32 error the handheld would give.
Result GuestError(FrondRapi* client, const frondDevice::Error& error) {
    using frondDevice::ErrorCode;
    if (error.ok()) return {};
    uint32_t code = uint32_t(error.native);
    if (!code) switch (error.code) {
        case ErrorCode::notFound: code = notFound; break;
        case ErrorCode::refused: code = accessDenied; break;
        case ErrorCode::noSpace: code = diskFull; break;
        case ErrorCode::alreadyExists: code = alreadyExists; break;
        default: break;
    }
    Result result = GuestError(client, code);
    // It names what a stopped change left on the handheld.
    if (error.code == ErrorCode::uncertain || error.code == ErrorCode::incomplete) result.detail = error.message;
    return result;
}

std::string Narrow(const Wide& text) {
    std::wstring_convert<std::codecvt_utf8_utf16<char16_t>, char16_t> convert;
    return convert.to_bytes(std::u16string(text.begin(), text.end() - 1));
}

// The volume a Windows path is on, and the path there. The first folder can be a storage of its own.
frondDevice::Path DevicePath(FrondRapi* client, const Wide& native) {
    std::string path = Narrow(native);
    std::replace(path.begin(), path.end(), '\\', '/');
    if (path.front() != '/') path.insert(path.begin(), '/');
    while (path.size() > 1 && path.back() == '/') path.pop_back();
    const size_t end = std::min(path.find('/', 1), path.size());
    std::u16string first = std::wstring_convert<std::codecvt_utf8_utf16<char16_t>, char16_t>().from_bytes(path.substr(0, end));
    first[0] = u'\\';
    const Wide folder(first.c_str(), first.c_str() + first.size() + 1);
    constexpr uint32_t storage = 0x110;
    uint32_t attributes = 0;
    if (end == 1 || !FrondRapiGetAttributes(client, folder.data(), &attributes) || (attributes & storage) != storage)
        return {"\\", path, {}};
    return {"\\" + path.substr(1, end - 1), end == path.size() ? "/" : path.substr(end), {}};
}

// Larger RAPI writes can stall on the DMA link.
constexpr uint32_t partSize = 1024;

// A file in ROM can't be moved aside. Where the handheld lets one be created over it, the new one covers it until it's
// removed.
Result CoverRom(FrondRapi* client, const Wide& path, const Bytes& bytes) {
    const auto handle = FrondRapiReplace(client, path.data());
    if (handle == UINT32_MAX) return GuestError(client, FrondRapiError(client));
    Result result;
    for (size_t at = 0; at < bytes.size() && !result.kind;) {
        uint32_t count = 0;
        if (!FrondRapiWritePart(client, handle, bytes.data() + at, uint32_t(std::min<size_t>(partSize, bytes.size() - at)), &count))
            result = GuestError(client, FrondRapiError(client));
        else if (!count) result = GuestError(client, diskFull);
        at += count;
    }
    if (FrondRapiConnected(client) && !FrondRapiCloseFile(client, handle) && !result.kind)
        result = GuestError(client, FrondRapiError(client));
    if (result.kind && FrondRapiConnected(client)) FrondRapiRemove(client, path.data());
    return result;
}

Result Execute(FrondRapi* client, Operation operation, const Wide& path, const Wide& extra, Bytes& bytes) {
    using frondDevice::ErrorCode;
    if (operation == Operation::exec)
        return FrondRapiRun(client, path.data(), extra.data()) ? Result{} : GuestError(client, FrondRapiError(client));
    const auto device = frondDevice::BorrowWindowsMobile(client, partSize);
    const auto at = DevicePath(client, path);
    switch (operation) {
        case Operation::get: {
            bool full = false;
            const auto read = device->Read(at, [&](const uint8_t* data, size_t size) {
                if ((full = bytes.size() + size > rapiPayloadLimit)) return false;
                bytes.insert(bytes.end(), data, data + size);
                return true;
            });
            if (full) return {"protocol", tooLarge, 0, true};
            return GuestError(client, read.error);
        }
        case Operation::put: {
            size_t sent = 0;
            const auto error = device->Write(at, frondDevice::WriteMode::replace, [&](uint8_t* out, size_t most) {
                const size_t size = std::min(most, bytes.size() - sent);
                std::copy_n(bytes.begin() + std::ptrdiff_t(sent), size, out);
                sent += size;
                return long(size);
            }).error;
            constexpr uint32_t inRom = 0x40;
            uint32_t attributes = 0;
            if (error.code == ErrorCode::refused && !sent && FrondRapiGetAttributes(client, path.data(), &attributes) &&
                attributes & inRom)
                return CoverRom(client, path, bytes);
            return GuestError(client, error);
        }
        case Operation::remove: {
            const auto there = device->Stat(at);
            if (there.ok() && there.value.folder) return GuestError(client, accessDenied);
            return GuestError(client, there.ok() ? device->Remove(at) : there.error);
        }
        case Operation::rename: {
            const auto to = DevicePath(client, extra);
            // The handheld copies a file that goes to another storage.
            if (to.volume != at.volume)
                return FrondRapiMove(client, path.data(), extra.data()) ? Result{} : GuestError(client, FrondRapiError(client));
            return GuestError(client, device->Rename(at, to.path));
        }
        case Operation::mkdir: {
            const auto error = device->MakeFolder(at);
            return error.code == ErrorCode::alreadyExists ? Result{} : GuestError(client, error);
        }
        case Operation::exec: break;
    }
    return {};
}

Result Dispatch(JsonDocument& request, std::string& data, bool& launched, RapiAccess& access) {
    const auto name = request["op"].as<JsonString>();
    const std::string_view op(name.isNull() ? "" : name.c_str(), name.size());
    Operation operation;
    if (op == "put") operation = Operation::put;
    else if (op == "get") operation = Operation::get;
    else if (op == "exec") operation = Operation::exec;
    else if (op == "remove") operation = Operation::remove;
    else if (op == "rename") operation = Operation::rename;
    else if (op == "mkdir") operation = Operation::mkdir;
    else return {"protocol", "Unknown operation."};

    Wide path, extra{0};
    if (!ReadWide(request["path"], path, false)) return {"protocol", "Expected a UTF-8 path."};
    if (operation == Operation::exec && request.containsKey("args") && !ReadWide(request["args"], extra, true))
        return {"protocol", "Expected UTF-8 args."};
    if (operation == Operation::rename && !ReadWide(request["destination"], extra, false))
        return {"protocol", "Expected a UTF-8 destination."};
    Bytes bytes;
    if (operation == Operation::put) {
        const auto data = request["data"].as<JsonString>();
        if (data.isNull()) return {"protocol", "Expected base64 data."};
        if (const auto error = Decode({data.c_str(), data.size()}, bytes)) return {"protocol", error};
    }
    const auto result = access.WithClient([&](RapiAccess::State state, FrondRapi* client) -> Result {
        if (state == RapiAccess::State::disconnected) return {"disconnected", "ActiveSync is disconnected."};
        if (state == RapiAccess::State::busy) return {"busy", "ActiveSync is syncing."};
        return Execute(client, operation, path, extra, bytes);
    });
    if (!result.kind && operation == Operation::get) data = Encode(bytes);
    if (!result.kind && operation == Operation::exec) launched = true;
    return result;
}

}  // namespace

RapiResponse RapiReply(std::string& line, RapiAccess& access) {
    if (line.size() > rapiLineLimit) return {rapiOversizedReply, true};
    size_t slots = 0;
    if (!JsonSyntax(line, slots)) return {rapiMalformedReply, true};

    // The request owns its string storage. The pool only holds the JSON structure.
    DynamicJsonDocument request(std::min(line.size() + 8192, JSON_ARRAY_SIZE(slots) + 128));
    if (deserializeJson(request, line.data(), line.size()) || !request.is<JsonObject>())
        return {rapiMalformedReply, true};

    std::string data;
    bool launched = false;
    const bool hasId = request.containsKey("id");
    const auto result = hasId ? Dispatch(request, data, launched, access)
                              : Result{"protocol", "Request needs an id."};
    // Write the id directly from the request pool and append the small reply object.
    std::string output = "{\"id\":";
    serializeJson(request["id"].as<JsonVariantConst>(), output);
    ArduinoJson::StaticJsonDocument<1024> reply;
    if (!result.kind && request["op"] == "get") reply["data"] = data.c_str();
    if (launched) reply["launched"] = true;
    reply["ok"] = !result.kind;
    if (result.kind) {
        reply["kind"] = result.kind;
        reply["message"] = result.detail.empty() ? result.message : result.detail.c_str();
        if (result.code) reply["code"] = result.code;
    }
    const auto fields = output.size();
    output.reserve(fields + data.size() + 192);
    serializeJson(reply, output);
    output[fields] = ',';
    output += '\n';
    return {std::move(output), !result.keepConnection && result.kind && std::string_view(result.kind) == "protocol"};
}

}  // namespace frondSync
