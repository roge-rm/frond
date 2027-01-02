#ifndef FROND_AXIM_UPDATER_H
#define FROND_AXIM_UPDATER_H

#include <cstddef>
#include <cstdint>
#include <vector>

// Dell's Axim X50, X50v, X51 and X51v Windows Mobile 5 updater images (.IMG).
// A bootloader section near the start holds the tables the OS key is made from,
// and the 40 MiB OS is at the end of the file. The keys are worked out from the
// file itself.
namespace aximUpdater {

inline constexpr size_t diskBytes = 40u << 20;
// What precedes the OS on the X50 and X50v, and on the X51 and X51v.
inline constexpr size_t x50HeadBytes = 0x80181;
inline constexpr size_t x51HeadBytes = 0x201202;

bool IsImageSize(size_t size);

// Turns a whole .IMG into its OS, in place. False if the file isn't one or its
// key can't be found, leaving `image` in no particular state. The result still
// needs checking as a disk: a damaged file can decode.
bool Decode(std::vector<uint8_t>& image);

}  // namespace aximUpdater

#endif  // FROND_AXIM_UPDATER_H
