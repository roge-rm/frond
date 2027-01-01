#ifndef FROND_CASIO_FIELDS_H
#define FROND_CASIO_FIELDS_H

#include "CasioWil.h"
#include "../sync/PocketOutlookRecord.h"

namespace frondDevice::casio {

using frondSync::PimKind;
using frondSync::PimRecord;

namespace fields {
using frondSync::RraRecord;
using frondSync::RraValue;

// Casio shares many property numbers with Pocket Outlook. The note is plain text.
// A task's due date shares a number with the recurrence blob but has a different type.
constexpr uint32_t note = 0x1000001f, due = 0x40150040, length = 0x42130013;
inline uint32_t outlook(PimKind kind, uint32_t tag) {
    if (kind == PimKind::tasks && tag == due) return 0x41050040;
    if (kind == PimKind::calendar && tag == length) return 0x42130003;
    return tag;
}

inline bool convert(PimKind kind, const Props& props, RraRecord& out, const std::string& zone) {
    for (const auto& [tag, data] : props) {
        if (kind != PimKind::contacts && (tag == 0x40150041 || tag == 0x42230002) &&
            std::any_of(data.begin(), data.end(), [](uint8_t n) { return n != 0; })) return false;
        const auto key = outlook(kind, tag);
        RraValue value{uint16_t(key >> 16), uint16_t(key), data};
        if (value.type == 31 && !data.empty() && data != Bytes{0, 0} && frondSync::RraTextData(RraText(value)) != data)
            return false;
        if (tag == note || value.type == 65 || value.id == frondSync::rraZoneId) continue;
        if ((value.type == 2 && data.size() != 2) || (value.type == 3 && data.size() != 4) ||
            (value.type == 64 && data.size() != 8)) return false;
        if (kind == PimKind::calendar && tag == length && (data[3] || data[2] || (data[1] * 256 + data[0]) > 31 * 1440))
            return false;
        out.values.push_back(std::move(value));
    }
    // Appointment start is UTC. The zone is for conversion only and stays off the wire.
    if (kind == PimKind::calendar) {
        auto value = frondSync::RraZone(zone);
        if (!value) return false;
        out.values.push_back(std::move(*value));
    }
    return true;
}

inline std::string field(const PimRecord& r, const char* name) {
    const auto at = r.fields.find(name);
    return at == r.fields.end() ? std::string() : at->second;
}
}  // namespace fields

inline bool decode(PimKind kind, const Props& props, PimRecord& record, const std::string& zone = {}) {
    frondSync::RraRecord raw;
    if (props.empty() || !fields::convert(kind, props, raw, zone)) return false;
    PimRecord item;
    switch (kind) {
        case PimKind::contacts:
            if (props.count(0x00040002) && props.at(0x00040002) != Bytes{0, 0}) return false;
            ApplyRraContact(raw, item);
            break;
        case PimKind::tasks: ApplyRraTask(raw, item); break;
        case PimKind::calendar:
            ApplyRraAppointment(raw, item);
            if (!item.fields.count("date")) return false;
            break;
        default: return false;
    }
    auto at = props.find(fields::note);
    if (at != props.end() && at->second.size() > 2)
        item.fields["note"] = frondSync::RraText({0x1000, 31, at->second});
    record = std::move(item);
    return true;
}

// Start with the handheld's properties on an edit so unsupported fields survive.
inline bool encode(const PimRecord& item, Props& props, const std::string& zone = {}) {
    frondSync::RraRecord raw;
    if (!fields::convert(item.kind, props, raw, zone)) return false;
    const auto repeat = fields::field(item, "repeatType");
    if (!repeat.empty() && repeat != "0") return false;
    PimRecord plain = item;
    plain.fields.erase("note");
    switch (item.kind) {
        case PimKind::contacts:
            if (item.secret) return false;
            EditRraContact(raw, plain);
            break;
        case PimKind::tasks: EditRraTask(raw, plain); break;
        case PimKind::calendar:
            if (!frondSync::PimDay(fields::field(item, "date"))) return false;
            EditRraAppointment(raw, plain);
            break;
        default: return false;
    }
    Props result = props;
    for (const auto& v : raw.values) {
        uint32_t tag = (uint32_t(v.id) << 16) | (v.type & ~frondSync::rraEmpty);
        if (v.id == frondSync::rraZoneId || v.id == frondSync::rraNoteId) continue;
        if (item.kind == PimKind::tasks) {
            if (tag == 0x00050002 || tag == 0x41260002) continue;
            if (tag == 0x41050040) tag = fields::due;
        }
        if (item.kind == PimKind::calendar) {
            if (tag == 0x41710003) continue;
            if (tag == 0x42130003) tag = fields::length;
        }
        if (v.type & frondSync::rraEmpty) result.erase(tag);
        else if (tag == 0x4509001f && !props.count(tag)) result[tag] = frondSync::RraTextData("Alarm1.wav");
        else result[tag] = v.data;
    }
    // Casio fills in the notification handle when it saves an appointment.
    if (item.kind == PimKind::calendar || item.kind == PimKind::tasks) {
        result.try_emplace(0x00020003, 4, 0);
        result.try_emplace(0x42230002, 2, 0);
    }
    const auto text = fields::field(item, "note");
    if (text.empty()) result.erase(fields::note);
    else result[fields::note] = frondSync::RraTextData(text);
    PimRecord check;
    if (!decode(item.kind, result, check, zone) || fields::field(check, "note") != text) return false;
    if (item.kind == PimKind::calendar) {
        for (const char* name : {"date", "startTime", "endTime"})
            if (fields::field(item, name) != fields::field(check, name)) return false;
    }
    props = std::move(result);
    return true;
}

inline void take(const PimRecord& from, PimRecord& to) {
    to.kind = from.kind;
    to.archived = to.deleted = false;
    to.category = from.category;
    if (from.kind != PimKind::contacts) to.secret = from.secret;
    if (from.kind == PimKind::contacts) {
        // Match phone numbers by label so an edit keeps a profile's slot assignments.
        frondSync::RraRecord raw;
        EditRraContact(raw, from);
        ApplyRraContact(raw, to);
        const auto note = fields::field(from, "note");
        if (note.empty()) to.fields.erase("note");
        else to.fields["note"] = note;
        return;
    }
    // Only clear fields that can be sent to this handheld.
    Props local;
    PimRecord shown;
    const auto zone = to.kind == PimKind::calendar ? frondSync::AirSyncBase64(Bytes(172)) : std::string();
    if (encode(to, local, zone) && decode(to.kind, local, shown, zone))
        for (const auto& [name, value] : shown.fields) to.fields.erase(name);
    for (const auto& [name, value] : from.fields) to.fields[name] = value;
}

}  // namespace frondDevice::casio

#endif
