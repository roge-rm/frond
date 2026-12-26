#ifndef FROND_POCKET_OUTLOOK_RECORD_H
#define FROND_POCKET_OUTLOOK_RECORD_H

// Pocket Outlook's own records, as replication sends them before Windows Mobile 5, against the profile's.

#include <optional>
#include <string>
#include <vector>

#include "PimRecord.h"
#include "Rra.h"

namespace frondSync {

// Puts a Pocket Outlook record in the contact. Each one is sent whole, so what it leaves out is cleared. With had,
// the record as it was before, only what is different since then is put in.
void ApplyRraContact(const RraRecord& in, PimRecord& contact, const RraRecord* had = nullptr);
// Changes the properties whose text in the record differs from the contact's, and leaves every other as it is:
// those that aren't known, categories after the first, numbers the contact has no room for, and a note with a
// drawing. An empty record becomes a new one.
void EditRraContact(RraRecord& record, const PimRecord& contact);

// The same for a task. A property like one already there may be needed to show it, and a new one gets all that the
// handheld gives its own. A repeat the profile can't hold stays on the handheld whatever the task has.
void ApplyRraTask(const RraRecord& in, PimRecord& task, const RraRecord* had = nullptr);
void EditRraTask(RraRecord& record, const PimRecord& task);
// Whether the task repeats in such a way.
bool RraTaskKeepsRepeat(const RraRecord& record);

// The same for an appointment. The handheld keeps times in UTC, and a repeating one's with the zone it was made in, so
// the record needs the handheld's zone with it: RraZone's value, which never goes to the handheld. When one is and how
// it repeats stay as they are there when the profile can't hold the repeat or an occurrence has changes of its own,
// but for the occurrences deleted here. An appointment without a date leaves a new record empty.
void ApplyRraAppointment(const RraRecord& in, PimRecord& event, const RraRecord* had = nullptr);
void EditRraAppointment(RraRecord& record, const PimRecord& event);
bool RraAppointmentKeepsRepeat(const RraRecord& record);
// How many occurrences have changes of their own, or 0 when they're the same ones as had's.
unsigned RraChangedOccurrences(const RraRecord& record, const RraRecord* had = nullptr);
constexpr uint16_t rraZoneId = 0xfff0;
// From a TIME_ZONE_INFORMATION in base64. Nothing when it isn't one.
std::optional<RraValue> RraZone(const std::string& zone);

// How a task or an appointment repeats, as the profile's repeat fields have it. Dates are YYYY-MM-DD.
struct RraRepeat {
    int type{0}, interval{1}, on{0}, occurrences{0}, weekStart{0};
    std::string start;  // the first occurrence
    std::string until;  // the last, or empty
    std::vector<std::string> deleted;  // occurrences that aren't there, also those that have changes of their own
    uint32_t moved{0};                 // and how many of them do
};
bool operator==(const RraRepeat& a, const RraRepeat& b);
// Nothing for a pattern the fields can't hold. What comes after the end date, such as the times of an
// appointment, isn't looked at. It begins at rest.
std::optional<RraRepeat> ReadRraRepeat(const Bytes& pattern, size_t* rest = nullptr);
// Up to the end date, without moved. Empty when there's no first date or it's out of range.
Bytes RraRepeatData(const RraRepeat& repeat);

// The note has a drawing, or something else in it that can't be read. It's never written, so it stays as it is on the
// handheld whatever the profile's says. Its typed text can still be shown here.
constexpr uint16_t rraNoteId = 0x0017;
bool RraKeepsNote(const RraRecord& record);

// Every kind of record has these. The handheld sorts them, a contact here has one: the first in the record as it's
// kept with its link, where ShowRraCategory puts it.
constexpr uint16_t rraCategoriesId = 0x4005;
std::vector<std::string> RraCategories(const RraRecord& record);
void ShowRraCategory(RraRecord& record, const std::string& category);

}  // namespace frondSync

#endif
