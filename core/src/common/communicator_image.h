#pragma once

#include "device_type5.h"
#include "sync/Sha256.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace communicatorImage {
inline constexpr uint32_t osFlashBase = 0x03c00000;
inline constexpr uint32_t userFlashBase = 0x03a00000;
inline constexpr size_t osFlashBytes = 4u << 20;
inline constexpr size_t userFlashBytes = 2u << 20;
inline constexpr std::array<size_t, 3> pieceBytes{1331200, 1433600, 1429504};
inline constexpr size_t biosOffset = 0x2f0000;
inline constexpr size_t biosBytes = 0x10000;
inline constexpr size_t resetOffset = osFlashBytes - 16;
using Bytes = std::vector<uint8_t>;

enum class Status { accepted, unrelated, unknownImage, invalidHeader, invalidPieces, phoneFirmware, updateCard };

struct Detection {
    Status status = Status::unrelated;
    DeviceType5 device = deviceTypeInvalid;
};

struct Image {
    Detection detection;
    Bytes osFlash;
    Bytes userFlash;
};

inline bool validHeader(std::string_view header) {
    constexpr std::array<uint32_t, 4> fields{osFlashBase, 0, osFlashBytes, 0};
    for (const auto expected : fields) {
        const auto first = header.find_first_not_of(" \t\r\n");
        if (first == std::string_view::npos) return false;
        header.remove_prefix(first);
        const auto token = header.substr(0, header.find_first_of(" \t\r\n"));
        uint32_t value = 0;
        const auto end = token.data() + token.size();
        const auto parsed = std::from_chars(token.data(), end, value, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != end || value != expected) return false;
        header.remove_prefix(token.size());
    }
    return header.find_first_not_of(" \t\r\n") == std::string_view::npos;
}

inline Detection inspect(const uint8_t* bytes, size_t size) {
    if (!bytes) return {};
    if (size == osFlashBytes) {
        constexpr std::array<uint8_t, 5> resetJump{0xea, 0xf0, 0xff, 0x00, 0xf0};
        constexpr std::string_view biosVendor = "General Software";
        const std::string_view bios(reinterpret_cast<const char*>(bytes + biosOffset), biosBytes);
        if (!std::equal(resetJump.begin(), resetJump.end(), bytes + resetOffset) ||
            bios.find(biosVendor) == std::string_view::npos)
            return {};

        struct Release {
            DeviceType5 device;
            std::string_view hash;
        };
        constexpr Release releases[]{
            {deviceTypeNokia9000, "db8e40d677daeb99fcdadad5488f2cd1ceba38146c42c2077be22f0c989ebc12"},
            {deviceTypeNokia9000i, "44a0440303acedd334dfc90d43f3c872f955659da752f9b0ce9759ace4e8b137"},
            {deviceTypeNokia9110i, "cd95fb0e4c2bbd60842f5b0f7238081bca4e9dbd2f9c62851240d9287491ed34"},
            {deviceTypeNokia9110i, "371721fd910c380c8176351b47f0e3f0144af97d6eb499bf88ec38afce5df3ed"},
            {deviceTypeNokia9110, "b9dd874b091f0651f00d2149a5bca3cfacce8cfbf943336d3ad2c9340cda40cd"},
            {deviceTypeNokia9110, "40366208d7527b1751cd0b49bb42b29d4ca329eae936fa068c89e69c7b507b28"},
            {deviceTypeNokia9110, "09d899e91d03bb79d2527b1226fd280f85c3bcdb552d0ccdbd18d2c197506b11"},
            {deviceTypeNokia9110, "383ef392f7457c1a930868e1e04959d3d07498983e105386031813cf32dbc7cd"},
        };
        const auto hash = frondSync::Sha256Hex(bytes, size);
        for (const auto& release : releases)
            if (hash == release.hash) return {Status::accepted, release.device};
        return {Status::unknownImage};
    }

    constexpr std::string_view cards[]{
        "e4bc4886cd4e3f1c53136fd90015cb772c9816d466e901e60837b8860dee7382",
        "789b390e1cf151b4160b8e9a58eac85a631fa2eabb2b80436d253bac81137fc8",
        "a99d180c2d80273bda2e216a02cc0bba8e12d7e83f572028d73a018ce8102a0b",
        "ffe215b16f13686f0b86ea88620f61f9c9b5a1b06650467c2a950e6a8c08de46",
        "b9323debfa02d3b0d19a3ae24eaa9e58ce194dd1f09eb94604e6ab1d276cdb14",
        "549cf230d85d6cf725f19509636e0036ab6776ca881c1a3ebcf2f0a792a0e820",
    };
    constexpr std::string_view phone[]{
        "71b540440c02410262b3377729ce4d8d660dc3f2d85a4f5dfc409d9fb61af5f9",
        "41fc28320a84035400263276508753f06cf557e1c95666d0b15a474b4868b459",
        "b03696ef5ad2e99c7d33790f005d355cb8ee6213b3364f31c3f1c9624c4b640f",
        "6ca4ed30c454b479c9a982885320fb8233941b3d5605d36dc3d43b9e82b06582",
        "e9b734dacb937ae3d7212c638cf07138893d9f51c6af766c9416b767bf1a23d1",
        "7c791cc5dfc063cc47554dbfeb341b9df5960118e0831dd529b9c45360e260be",
        "b2666983b5b6f924a8aaeaf22b3c43d81f71787c09cdc1fff56889f1e5c9475b",
        "e53a93c4c5220d98010eff306d5cc48ce437df452c11adb047c4d3098439246c",
        "d2a17305319bfc6923ab112f1cd9786d07f94b31bccc18650e7a7e4219245913",
        "0b9aff8da6620e25191c248bd50b24ed95fe855bada43536388a801d40b32504",
        "1d253a6376df66e729cf42cd8e9728960586dac05f2a3457f4807fb2996432a6",
    };
    if (size == 4030464) {
        const auto hash = frondSync::Sha256Hex(bytes, size);
        if (std::find(std::begin(cards), std::end(cards), hash) != std::end(cards))
            return {Status::updateCard};
    } else if (size == 984120 || size == 65608) {
        const auto hash = frondSync::Sha256Hex(bytes, size);
        if (std::find(std::begin(phone), std::end(phone), hash) != std::end(phone))
            return {Status::phoneFirmware};
    }
    return {};
}

inline const char* error(Status status) {
    switch (status) {
        case Status::accepted: return nullptr;
        case Status::unrelated: return "Choose a Nokia Communicator PDA flash image.";
        case Status::unknownImage: return "This Nokia Communicator PDA flash image has not been qualified.";
        case Status::invalidHeader: return "The Nokia Communicator flash header is invalid.";
        case Status::invalidPieces: return "Choose all three Nokia 9000 PDA flash pieces in .001 to .003 order.";
        case Status::phoneFirmware: return "Choose the PDA flash image. The Nokia phone firmware cannot boot it.";
        case Status::updateCard: return "Choose the PDA flash image. This file is an MMC update card.";
    }
    return "The Nokia Communicator firmware could not be imported.";
}

inline Image importImage(Bytes bytes, std::optional<std::string_view> header = std::nullopt) {
    const auto result = inspect(bytes.data(), bytes.size());
    if (result.status != Status::accepted) return {result, {}, {}};
    if (header && !validHeader(*header)) return {{Status::invalidHeader}, {}, {}};
    return {result, std::move(bytes), Bytes(userFlashBytes, 0xff)};
}

inline Image importPieces(const std::array<Bytes, 3>& pieces,
                          std::optional<std::string_view> header = std::nullopt) {
    for (size_t i = 0; i < pieceBytes.size(); ++i)
        if (pieces[i].size() != pieceBytes[i]) return {{Status::invalidPieces}, {}, {}};

    Bytes joined;
    joined.reserve(osFlashBytes);
    for (const auto& piece : pieces) joined.insert(joined.end(), piece.begin(), piece.end());
    const auto result = inspect(joined.data(), joined.size());
    if (result.device != deviceTypeNokia9000 && result.device != deviceTypeNokia9000i)
        return {{Status::invalidPieces}, {}, {}};
    if (header && !validHeader(*header)) return {{Status::invalidHeader}, {}, {}};
    return {result, std::move(joined), Bytes(userFlashBytes, 0xff)};
}
} // namespace communicatorImage
