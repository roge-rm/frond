#ifndef FROND_DEVICE_EMULATOR_FILES_H
#define FROND_DEVICE_EMULATOR_FILES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace deviceEmulatorFiles {

namespace detail {
inline bool contains(size_t size, size_t offset, size_t length) {
    return offset <= size && length <= size - offset;
}

inline bool consume(size_t& remaining, size_t count) {
    if (count > remaining) return false;
    remaining -= count;
    return true;
}

inline uint16_t le16(const uint8_t* bytes) {
    return uint16_t(bytes[0]) | (uint16_t(bytes[1]) << 8);
}

inline uint32_t le32(const uint8_t* bytes) {
    return uint32_t(le16(bytes)) | (uint32_t(le16(bytes + 2)) << 16);
}

inline std::u16string utf16(const uint8_t* bytes, size_t chars) {
    std::u16string name;
    name.reserve(chars);
    for (size_t i = 0; i < chars; ++i) name.push_back(le16(bytes + 2 * i));
    return name;
}
}  // namespace detail

// Plain LZ77 from MS-XCA, with the output length supplied by the IMGFS chunk table.
inline bool decodeXpress(const uint8_t* input, size_t inputSize, uint8_t* output, size_t outputSize) {
    size_t cursor = 0;
    size_t written = 0;
    uint32_t flags = 0;
    unsigned bits = 0;
    std::optional<unsigned> highNibble;

    while (written < outputSize) {
        if (bits == 0) {
            if (!detail::contains(inputSize, cursor, 4)) return false;
            flags = detail::le32(input + cursor);
            cursor += 4;
            bits = 32;
        }

        if (!(flags & (uint32_t{1} << --bits))) {
            if (cursor == inputSize) return false;
            output[written++] = input[cursor++];
            continue;
        }

        if (!detail::contains(inputSize, cursor, 2)) return false;
        const uint16_t match = detail::le16(input + cursor);
        cursor += 2;
        const size_t distance = (match >> 3) + 1;
        uint64_t length = match & 7;
        if (length == 7) {
            if (highNibble) {
                length = *highNibble;
                highNibble.reset();
            } else {
                if (cursor == inputSize) return false;
                const uint8_t nibbles = input[cursor++];
                length = nibbles & 15;
                highNibble = nibbles >> 4;
            }
            if (length == 15) {
                if (cursor == inputSize) return false;
                length = input[cursor++];
                if (length == 255) {
                    if (!detail::contains(inputSize, cursor, 2)) return false;
                    length = detail::le16(input + cursor);
                    cursor += 2;
                    if (length == 0) {
                        if (!detail::contains(inputSize, cursor, 4)) return false;
                        length = detail::le32(input + cursor);
                        cursor += 4;
                    }
                    if (length < 22) return false;
                    length -= 22;
                }
                length += 15;
            }
            length += 7;
        }
        length += 3;
        if (distance > written || length > outputSize - written) return false;
        for (size_t end = written + size_t(length); written < end; ++written)
            output[written] = output[written - distance];
    }
    return true;
}

struct ImgfsStream {
    uint32_t size;
    uint32_t chunkTable;
    uint32_t chunkTableSize;
};

struct ImgfsSection {
    std::u16string name;
    ImgfsStream stream;
};

struct ImgfsEntry {
    std::u16string name;
    ImgfsStream stream;
    uint32_t attributes;
    std::vector<ImgfsSection> sections;
};

class Imgfs {
   public:
    // The partition starts at the GUID in the flat NOR image. Keep its bytes alive while reading.
    static std::optional<Imgfs> open(const uint8_t* partition, size_t physicalSize) {
        const std::array<uint8_t, 16> signature{
            0xf8, 0xac, 0x2c, 0x9d, 0xe3, 0xd4, 0x2b, 0x4d,
            0xbd, 0x30, 0x91, 0x6e, 0xd8, 0x4f, 0x31, 0xdc,
        };
        if (physicalSize < 0x30 || !std::equal(signature.begin(), signature.end(), partition) ||
            detail::le32(partition + 0x18) != 1 || detail::le32(partition + 0x1c) != entrySize ||
            detail::le32(partition + 0x24) != sectorSize || detail::le32(partition + 0x28) != sectorSize ||
            std::memcmp(partition + 0x2c, "XPR", 4) != 0)
            return std::nullopt;
        return Imgfs(partition, physicalSize);
    }

    std::optional<std::vector<ImgfsEntry>> entries() const {
        std::vector<ImgfsEntry> result;
        std::unordered_set<uint32_t> directorySectors;
        std::unordered_set<uint32_t> sectionEntries;
        std::array<uint8_t, sectorSize> sector;
        // Charge each referenced record and name even when its storage is shared.
        size_t remaining = logicalSize;
        uint32_t offset = sectorSize;
        while (offset) {
            if (offset % sectorSize || !directorySectors.insert(offset).second ||
                !copy(offset, sector.data(), sector.size()) || detail::le32(sector.data()) != 0x2f5314ce)
                return std::nullopt;
            offset = detail::le32(sector.data() + 4);
            for (size_t pos = 8; detail::contains(sector.size(), pos, entrySize); pos += entrySize) {
                const uint8_t* entry = sector.data() + pos;
                const uint32_t kind = detail::le32(entry);
                if (kind != 0xfffffefe && kind != 0xfffff6fe) continue;
                const auto chars = detail::le16(entry + 12);
                if (chars > maxNameChars || !detail::consume(remaining, entrySize + 2 * size_t(chars)))
                    return std::nullopt;
                auto name = entryName(entry, chars);
                if (!name || detail::le32(entry + 4)) return std::nullopt;
                ImgfsEntry file{std::move(*name), {
                    detail::le32(entry + 24), detail::le32(entry + 44), detail::le32(entry + 48),
                }, detail::le32(entry + 28), {}};
                uint32_t section = detail::le32(entry + 8);
                while (section) {
                    std::array<uint8_t, entrySize> record;
                    if (!detail::consume(remaining, record.size()) || !sectionEntries.insert(section).second ||
                        !copy(section, record.data(), record.size()) ||
                        detail::le32(record.data()) != 0xfffff6fd || detail::le32(record.data() + 4))
                        return std::nullopt;
                    file.sections.push_back({detail::utf16(record.data() + 16, 4), {
                        detail::le32(record.data() + 24), detail::le32(record.data() + 28),
                        detail::le32(record.data() + 32),
                    }});
                    section = detail::le32(record.data() + 8);
                }
                result.push_back(std::move(file));
            }
        }
        return result;
    }

    std::optional<std::vector<uint8_t>> read(const ImgfsStream& stream) const {
        constexpr size_t chunkEntrySize = 8;
        if (stream.chunkTableSize % chunkEntrySize ||
            !detail::contains(logicalSize, stream.chunkTable, stream.chunkTableSize) ||
            stream.size > logicalSize)
            return std::nullopt;

        std::vector<uint8_t> bytes;
        std::array<uint8_t, sectorSize> compressed;
        for (size_t i = 0; i < stream.chunkTableSize; i += chunkEntrySize) {
            std::array<uint8_t, chunkEntrySize> chunk;
            if (!copy(size_t(stream.chunkTable) + i, chunk.data(), chunk.size())) return std::nullopt;
            const uint16_t packed = detail::le16(chunk.data());
            const uint16_t expanded = detail::le16(chunk.data() + 2);
            const uint32_t offset = detail::le32(chunk.data() + 4);
            if (packed == 0 && expanded == 0) break;
            if (packed == 0 || packed > expanded || expanded > sectorSize || expanded > stream.size - bytes.size())
                return std::nullopt;

            const size_t end = bytes.size();
            bytes.resize(end + expanded);
            if (packed == expanded) {
                if (!copy(offset, bytes.data() + end, packed)) return std::nullopt;
            } else if (!copy(offset, compressed.data(), packed) ||
                       !decodeXpress(compressed.data(), packed, bytes.data() + end, expanded)) {
                return std::nullopt;
            }
        }
        if (bytes.size() != stream.size) return std::nullopt;
        return bytes;
    }

   private:
    static constexpr size_t sectorSize = 0x1000;
    static constexpr size_t eraseBlockSize = 16 * sectorSize;
    static constexpr size_t eraseBlockData = 15 * sectorSize;
    static constexpr size_t entrySize = 0x34;
    static constexpr size_t maxNameChars = 260;

    Imgfs(const uint8_t* bytes, size_t size)
        : bytes(bytes),
          logicalSize(size / eraseBlockSize * eraseBlockData + std::min(size % eraseBlockSize, eraseBlockData)) {}

    bool copy(size_t offset, uint8_t* destination, size_t length) const {
        if (!detail::contains(logicalSize, offset, length)) return false;
        // The last sector of every erase block holds NOR sector information.
        while (length) {
            const size_t inBlock = offset % eraseBlockData;
            const size_t physicalOffset = offset / eraseBlockData * eraseBlockSize + inBlock;
            const size_t count = std::min(length, eraseBlockData - inBlock);
            std::memcpy(destination, bytes + physicalOffset, count);
            offset += count;
            destination += count;
            length -= count;
        }
        return true;
    }

    std::optional<std::u16string> entryName(const uint8_t* entry, uint16_t chars) const {
        const uint16_t storage = detail::le16(entry + 14);
        if (chars == 0 || (storage != 0 && storage != 2)) return std::nullopt;
        if (storage == 0 && chars <= 4) return detail::utf16(entry + 16, chars);
        // A long name can be stored directly or in a tagged directory entry.
        const size_t headerSize = storage == 2 ? 4 : 0;
        const uint32_t offset = detail::le32(entry + 20);
        const size_t length = headerSize + 2 * size_t(chars);
        std::array<uint8_t, 4 + 2 * maxNameChars> name;
        if (!copy(offset, name.data(), length) ||
            (headerSize && detail::le32(name.data()) != 0xfffffefb))
            return std::nullopt;
        return detail::utf16(name.data() + headerSize, chars);
    }

    const uint8_t* bytes;
    size_t logicalSize;
};

struct CeHiveKey {
    std::u16string name;
    uint32_t previous;
    uint32_t lastChild;
    uint32_t lastValue;
};

struct CeHiveValue {
    std::u16string name;
    uint32_t previous;
    uint16_t type;
    std::vector<uint8_t> data;
};

struct CeHive {
    // Last top-level key for HKEY_CLASSES_ROOT, HKEY_CURRENT_USER and HKEY_LOCAL_MACHINE.
    std::array<uint32_t, 3> roots{};
    std::unordered_map<uint32_t, CeHiveKey> keys;
    std::unordered_map<uint32_t, CeHiveValue> values;
};

inline std::optional<CeHive> readCeHive(const uint8_t* bytes, size_t size) {
    constexpr size_t index = 0x1000;
    constexpr size_t base = 0x5000;
    constexpr size_t entriesPerTable = 1024;
    constexpr size_t tableHeader = 12;
    constexpr size_t recordHeader = 12;
    constexpr uint32_t idMask = 0x00ffffff;
    if (size < base || detail::le32(bytes) != 0x400 || std::memcmp(bytes + 8, "EKIM", 4) != 0)
        return std::nullopt;
    const uint32_t effectiveSize = detail::le32(bytes + 0x20);
    if (effectiveSize < base || effectiveSize > size) return std::nullopt;

    CeHive hive;
    bool hasRoots = false;
    // Overlapping indexed records must stay within the hive size in total.
    size_t remaining = effectiveSize;
    for (size_t i = 0; i < entriesPerTable; ++i) {
        const uint32_t relative = detail::le32(bytes + index + i * 4);
        if (i && relative == 0) continue;
        const uint64_t offset = uint64_t(base) + relative;
        if (offset > effectiveSize ||
            !detail::contains(effectiveSize, size_t(offset), tableHeader + entriesPerTable * 4))
            return std::nullopt;
        const uint8_t* table = bytes + size_t(offset);
        if (detail::le32(table) != 0x20001004 || detail::le32(table + 8) != i) return std::nullopt;
        for (size_t j = 0; j < entriesPerTable; ++j) {
            const uint32_t slot = detail::le32(table + tableHeader + j * 4);
            if (!(slot & 1)) continue;
            const size_t position = base + (slot & 0x0ffffffc);
            if (!detail::contains(effectiveSize, position, recordHeader)) return std::nullopt;
            const uint8_t* record = bytes + position;
            const uint16_t length = detail::le16(record);
            const uint16_t kind = detail::le16(record + 2);
            const uint32_t id = detail::le32(record + 8);
            if (id != i * entriesPerTable + j ||
                !detail::contains(effectiveSize, position + recordHeader, length) ||
                !detail::consume(remaining, recordHeader + length))
                return std::nullopt;
            const uint8_t* payload = record + recordHeader;
            if (kind == 0xb000 && id == 0) {
                if (length < hive.roots.size() * 4) return std::nullopt;
                for (size_t k = 0; k < hive.roots.size(); ++k)
                    hive.roots[k] = detail::le32(payload + k * 4) & idMask;
                hasRoots = true;
            } else if (kind == 0xc000 && id != 0) {
                constexpr size_t nameOffset = 16;
                if (length < nameOffset) return std::nullopt;
                const uint32_t chars = detail::le32(payload + 12);
                if (chars > (length - nameOffset) / 2) return std::nullopt;
                hive.keys.emplace(id, CeHiveKey{
                    detail::utf16(payload + nameOffset, chars), detail::le32(payload) & idMask,
                    detail::le32(payload + 4) & idMask, detail::le32(payload + 8) & idMask,
                });
            } else if (kind == 0xd000 && id != 0) {
                constexpr size_t nameOffset = 10;
                if (length < nameOffset) return std::nullopt;
                const uint16_t dataSize = detail::le16(payload + 6);
                const uint16_t chars = detail::le16(payload + 8);
                const size_t dataOffset = nameOffset + size_t(chars) * 2;
                if (!detail::contains(length, dataOffset, dataSize)) return std::nullopt;
                hive.values.emplace(id, CeHiveValue{
                    detail::utf16(payload + nameOffset, chars), detail::le32(payload) & idMask,
                    detail::le16(payload + 4), {payload + dataOffset, payload + dataOffset + dataSize},
                });
            } else {
                return std::nullopt;
            }
        }
    }
    if (!hasRoots) return std::nullopt;
    for (const auto root : hive.roots)
        if (root && !hive.keys.count(root)) return std::nullopt;
    for (const auto& [id, key] : hive.keys) {
        if (key.previous == id || key.lastChild == id || (key.previous && !hive.keys.count(key.previous)) ||
            (key.lastChild && !hive.keys.count(key.lastChild)) || (key.lastValue && !hive.values.count(key.lastValue)))
            return std::nullopt;
    }
    for (const auto& [id, value] : hive.values)
        if (value.previous == id || (value.previous && !hive.values.count(value.previous))) return std::nullopt;
    return hive;
}

}  // namespace deviceEmulatorFiles

#endif
