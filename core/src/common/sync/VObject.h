#ifndef FROND_SYNC_V_OBJECT_H
#define FROND_SYNC_V_OBJECT_H

// vCard 2.1 and vCalendar 1.0 objects as Symbian phones send them over SyncML, and their
// conversion to and from profile records.
//
// A phone merges a contact it is sent with its own: properties left out stay and empty ones are
// cleared. A calendar entry it is sent replaces its own whole. So a write starts from the
// device's last known copy of the item, and what doesn't map is kept on both sides.
//
// Times are the device's wall clock, whatever zone it is set to, though they end in Z.
// Mapped: contact names, company, department, job title, web page, birthday, note, work and home
// addresses, and up to seven phone numbers and e-mail addresses; events within a day, all-day
// events, repeats Palm can express with their exceptions, alarms, text, note, location and
// privacy; tasks without a repeat. An item that doesn't map stays on the device only.

#include <string>
#include <vector>

#include "PimRecord.h"

namespace frondSync {

struct VProperty {
    std::string name;                 // upper case
    std::vector<std::string> params;  // as written, without the encoding and character set
    std::string value;                // UTF-8, with the backslash escapes left in
    bool binary{false};               // base64 kept as text

    bool Has(const char* param) const;
    std::string Label() const;  // name and params, joined by semicolons
};

struct VObject {
    std::string kind;  // VCARD, VEVENT or VTODO
    std::vector<VProperty> properties;

    const VProperty* Find(const char* name) const;
    std::string Text(const char* name) const;  // the value without escapes
};

// Reads one contact, event or task. False for text that isn't one.
bool ParseVObject(const std::string& text, VObject& out, std::string& error);
std::string WriteVObject(const VObject& object);

enum class VItem { mapped, deviceOnly, unreadable };
// The mapped fields of a device's item.
VItem ReadVItem(const std::string& text, PimRecord& record);
// Text that is equal for two records whose mapped fields say the same.
std::string VItemKey(const PimRecord& record);
// The key of a record as a device gives it back, with defaults filled in and units settled.
std::string VItemDeviceKey(const PimRecord& record);
// Takes the mapped fields of a ReadVItem record into a profile record. With the device's last copy
// before, only what the device changed since.
void ApplyVItem(const PimRecord& from, PimRecord& to, const PimRecord* before = nullptr);
// Whether two copies of an item with the same device ID look like one item that was edited, not
// two items that used the ID in turn.
bool SameVItem(const std::string& before, const std::string& after);

struct VItemWrite {
    std::string send;  // the item for the device
    std::string view;  // the device's copy once it has taken it
};
// Writes a profile record over the device's copy, or as a new item when that is empty. False when
// the device can't hold it.
bool WriteVItem(const PimRecord& record, const std::string& before, VItemWrite& out);

}  // namespace frondSync

#endif
