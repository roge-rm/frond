#include "RapiListener.h"

#include <algorithm>
#include <array>
#include <codecvt>
#include <locale>
#include <vector>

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
};

Result GuestError(FrondRapi* client, uint32_t code) {
    if (!FrondRapiConnected(client)) return {"disconnected", "ActiveSync disconnected."};
    if (!code) code = 31;  // ERROR_GEN_FAILURE
    return {"guest", code == 2 ? "File not found." : "Windows Mobile call failed.", code};
}

Result Transfer(FrondRapi* client, Operation operation, const Wide& path, Bytes& bytes) {
    const bool reading = operation == Operation::get;
    auto handle = reading ? FrondRapiOpenFile(client, path.data()) : FrondRapiReplace(client, path.data());
    if (handle == UINT32_MAX) return GuestError(client, FrondRapiError(client));

    Result result;
    // Larger RAPI writes can stall on the DMA link.
    constexpr uint32_t chunk = 1024;
    if (reading) {
        std::array<uint8_t, chunk> buffer;
        for (;;) {
            uint32_t count = 0;
            const auto size = std::min<size_t>(chunk, rapiPayloadLimit + 1 - bytes.size());
            if (!FrondRapiRead(client, handle, buffer.data(), size, &count)) {
                result = GuestError(client, FrondRapiError(client));
                break;
            }
            if (!count) break;
            if (bytes.size() + count > rapiPayloadLimit) {
                result = {"protocol", tooLarge, 0, true};
                break;
            }
            bytes.insert(bytes.end(), buffer.begin(), buffer.begin() + count);
        }
    } else {
        for (size_t offset = 0; offset < bytes.size(); offset += chunk) {
            if (!FrondRapiWrite(client, handle, bytes.data() + offset, std::min<size_t>(chunk, bytes.size() - offset))) {
                result = GuestError(client, FrondRapiError(client));
                break;
            }
        }
    }
    if (!FrondRapiCloseFile(client, handle) && !result.kind)
        return GuestError(client, FrondRapiError(client));
    return result;
}

Result Execute(FrondRapi* client, Operation operation, const Wide& path, const Wide& extra, Bytes& bytes) {
    bool ok = false;
    switch (operation) {
        case Operation::put:
        case Operation::get: return Transfer(client, operation, path, bytes);
        case Operation::exec: ok = FrondRapiRun(client, path.data(), extra.data()); break;
        case Operation::remove: ok = FrondRapiRemove(client, path.data()); break;
        case Operation::rename: ok = FrondRapiMove(client, path.data(), extra.data()); break;
        case Operation::mkdir: ok = FrondRapiMakeDirectory(client, path.data()); break;
    }
    return ok ? Result{} : GuestError(client, FrondRapiError(client));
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
        reply["message"] = result.message;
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
