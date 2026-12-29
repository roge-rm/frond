#ifndef FROND_ACTIVE_SYNC_WIRE_H
#define FROND_ACTIVE_SYNC_WIRE_H

// The start of an ActiveSync connection, for ActiveSyncSession and the device access API. These throw a
// std::runtime_error with a sentence for the user.

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "SyncStream.h"
#include "SynceRapi.h"

namespace frondSync {

// From the handheld's information record. Texts are zero-terminated.
struct ActiveSyncInfo {
    std::string guid;  // empty from a handheld before Windows Mobile 5, see ReadActiveSyncGuid
    std::vector<uint16_t> name;
    std::vector<uint16_t> model;
    uint32_t partner{0};
};

// Gets the handheld past its password, or throws. Takes its Windows CE version and the number for its password:
// the key to send it with, or UINT32_MAX when it's entered on the handheld.
using ActiveSyncUnlocker = std::function<void(const ActiveSyncInfo&, uint32_t major, uint32_t minor, uint32_t state)>;

// Windows Mobile 5 and 6, over both of the handheld's connections to port 990. rapi isn't read until the handheld
// has been asked to open it. Changes nothing on it.
ActiveSyncInfo ConnectActiveSync(SyncStream& control, SyncStream& rapi, const ActiveSyncUnlocker& unlock);
// Before Windows Mobile 5. passwordKey is set when the handheld wants its password next.
ActiveSyncInfo ConnectLegacyActiveSync(SyncStream& control, std::optional<uint8_t>& passwordKey);
// The number a handheld before Windows Mobile 5 is known by, read from its registry, in hexadecimal.
std::string ReadActiveSyncGuid(FrondRapi* legacy);

// A password as it goes to the handheld: a 16 bit size, then the text with its ending zero as UTF-16, each byte
// XORed with the key. All of it little endian. Never log it.
struct ActiveSyncPassword {
    static constexpr size_t longest = 255;
    // Windows Mobile 5 closes the connection on more than 80 bytes, the ending zero included.
    static constexpr size_t longestWm5 = 39;
    ActiveSyncPassword(const std::u16string& text, uint8_t key);
    ~ActiveSyncPassword() { Clear(); }
    ActiveSyncPassword(const ActiveSyncPassword&) = delete;
    ActiveSyncPassword& operator=(const ActiveSyncPassword&) = delete;
    void Clear();
    std::array<uint8_t, 2 + 2 * (longest + 1)> bytes{};
    size_t size{0};
};

}  // namespace frondSync

#endif
