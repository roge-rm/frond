#ifndef FROND_SYNC_PIM_RECORD_H
#define FROND_SYNC_PIM_RECORD_H

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "PalmDb.h"

namespace frondSync {

enum class PimKind { contacts, calendar, tasks, memos };
enum class PimAction { synchronize, desktopOverwrites, handheldOverwrites, skip };
enum class PalmPimFormat { classic, garnet };

struct PimRecord {
    int64_t id{0};
    PimKind kind{PimKind::memos};
    int64_t revision{0};  // Required when updating an existing record.
    std::string category;
    bool secret{false}, archived{false}, deleted{false};

    // UTF-8 text, dates as YYYY-MM-DD and local times as HH:MM. Keys are shared by both
    // Palm formats. An absent field differs from a present empty field.
    // Fields that not every device has are absent until one of them says something, and empty once it was cleared:
    // - endDate: the day a timed event ends when that's after its date. endTime is the time on that day.
    // - busyStatus: 0 free, 1 tentative, 2 busy, 3 out of office. Not kept while it was never anything but 2.
    // - dueTime: the time on a task's dueDate.
    // - airsync.moved in extras: the changed occurrences of a repeating event, as AirSync has them (AirSync.cpp).
    std::map<std::string, std::string> fields;
    std::map<std::string, Bytes> extras;  // Format-specific fields with no common representation.
};

// An index of possible matches. Sharing a key alone never proves identity.
std::vector<std::string> PimMatchKeys(const PimRecord& record);
const char* PimKindName(PimKind kind);
const char* PimActionName(PimAction action);
bool ParsePimKind(const std::string& name, PimKind& kind);
bool ParsePimAction(const std::string& name, PimAction& action);

std::string PalmPimText(const Bytes& raw);
bool EncodePalmPimText(const std::string& utf8, Bytes& out);
bool DecodePalmPim(PimKind kind, PalmPimFormat format, const Bytes& data, PimRecord& out, std::string& error);
bool EncodePalmPim(const PimRecord& record, PalmPimFormat format, Bytes& out, std::string& error);

// Only fields represented by this wire format are replaced. hadPhoto: the handheld had a photo of this contact, so one
// that isn't there now was removed.
void ApplyPalmPim(const PimRecord& decoded, PalmPimFormat format, PimRecord& record, bool hadPhoto = false);

// A photo on a Garnet handheld is the profile's airsyncPicture, unless they were never the same: then each side keeps its
// own. An encoded record leaves out one it has no room for.
bool HasPalmPhoto(const PimRecord& decoded);
bool HasPalmPhoto(PimKind kind, PalmPimFormat format, const Bytes& data);
PimRecord WithoutPalmPhoto(PimRecord record);
constexpr char palmPhotosKey[] = "palm-photos";  // the device value with the ids of the records there that have one
std::set<uint32_t> ReadPalmPhotos(const std::string& text);
std::string WritePalmPhotos(const std::set<uint32_t>& ids);

constexpr char pimMovedKey[] = "airsync.moved";

// A YYYY-MM-DD date as days since 1970 and back. No value for anything else.
std::optional<int64_t> PimDay(const std::string& date);
std::string PimDate(int64_t day);

// Whether a timed event ends after the day it starts.
bool PimEndsLater(const PimRecord& record);
// The end of a timed event for a device where it has to be on the same day: 23:59 for one that ends later.
std::string PimDayEnd(const PimRecord& record);
// For a change from a device that only has PimDayEnd: an end it left alone stays the real one, and moves with the date.
void KeepPimEnd(const PimRecord& before, PimRecord& after);
// The same for a change made in an editor that shows the record's own endTime, where a removed field was cleared.
void KeepEditedPim(const PimRecord& before, PimRecord& after);

// For matching a record to an item that was never linked to it: the item without what the record never said, and a
// record without any of those fields.
PimRecord PimAsSaid(PimRecord item, const PimRecord& record);
PimRecord PimBasics(PimRecord record);
// Adds what the item says and the record never did. True when there was something.
bool AddUnsaidPim(const PimRecord& item, PimRecord& record);

// The base64 AirSync has pictures in.
std::string AirSyncBase64(const Bytes& data);
bool AirSyncUnbase64(const std::string& text, Bytes& out);

}  // namespace frondSync

#endif
