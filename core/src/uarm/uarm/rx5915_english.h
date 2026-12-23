#ifndef FROND_RX5915_ENGLISH_H
#define FROND_RX5915_ENGLISH_H

// The HP iPAQ rx5915's French ROM in English: language 0x409 with Canadian formats (locale 0x1009), and the English
// Start menu folders the shell then reads. It changes copies only, worked out from the user's own ROM. The ROM is
// untrusted, and each function changes all of what it's given or nothing.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rx5915English {

// The kernel region: initflashfiles.dat makes the English folders, and boot.hv names English.
bool PatchXip(std::vector<uint8_t>& xip, std::string& why);

// DSK1 as whole sectors. The values in IMGFS's default.hv and user.hv, in new chunks in the partition's erased end,
// with a record there of what Restore puts back.
bool PatchDisk(std::vector<uint8_t>& disk, std::string& why);
// The disk as it was before PatchDisk. False for one without the record.
bool RestoreDisk(std::vector<uint8_t>& disk);

// The sector that holds the record on a patched disk, the IMGFS partition's last. 0 when the first sector has no
// such partition.
uint32_t RecordSector(const uint8_t* mbr);
bool IsRecord(const uint8_t* sector);

}  // namespace rx5915English

#endif
