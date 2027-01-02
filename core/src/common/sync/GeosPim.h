#pragma once

#include <algorithm>
#include <charconv>

#include "../../uarm/uarm/nokia_geos_contacts.h"
#include "PimMerge.h"
#include "Sha256.h"

namespace frondSync {

inline bool DecodeGeosContacts(const std::string& input, std::map<uint32_t, PimGuest>& entries,
                               std::vector<uint32_t>& order, unsigned& unsupported) {
    if (input.size() > 1024 * 1024) return false;
    const auto contacts = frond::nokiaGeos::parseContactExport(input);
    if (!contacts || contacts->empty()) return false;
    for (const auto& contact : *contacts) {
        PimRecord r;
        r.kind = PimKind::contacts;
        std::string raw;
        unsigned phone = 0;
        for (const auto& f : contact) {
            raw += f.type + '\0' + f.label + '\0' + f.value + '\0';
            if (f.value.empty()) continue;
            if (f.type == "Name") r.fields.emplace("lastName", f.value);
            else if (f.type == "Notes") r.fields.emplace("note", f.value);
            else if (f.type == "Company") r.fields.emplace("company", f.value);
            else if (f.type == "Job Title") r.fields.emplace("title", f.value);
            else if (f.type == "Address") r.fields.emplace("street", f.value);
            else if (f.type == "URL") r.fields.emplace("webpage", f.value);
            else if (phone < 7 && (f.type == "Phone" || f.type == "Tel" || f.type == "Mail" || f.type == "Fax" || f.type == "Mobile" ||
                                   f.type == "Email" || f.type == "E-mail")) {
                const auto slot = std::to_string(++phone);
                r.fields["phone" + slot] = f.value;
                r.fields["phoneLabel" + slot] = f.type == "Fax" ? "2" : f.type == "Mobile" ? "7" :
                                                (f.type == "Phone" || f.type == "Tel") ? "5" : "4";
            }
        }
        const auto& name = r.fields["lastName"];
        if (contact.empty()) return false;
        if (name.empty() ||
            std::any_of(raw.begin(), raw.end(), [](unsigned char c) { return c >= 127 && c < 160; })) {
            ++unsupported;
            continue;
        }
        // PC Suite sends Latin-1. Keep the original bytes for linking.
        for (auto& [key, value] : r.fields) {
            std::string utf8;
            for (unsigned char byte : value) {
                if (byte < 128) utf8 += char(byte);
                else {
                    utf8 += char(0xc0 | (byte >> 6));
                    utf8 += char(0x80 | (byte & 63));
                }
            }
            value = std::move(utf8);
        }
        r.extras["geos.contact"] = Bytes(raw.begin(), raw.end());
        // This format has no record IDs. Keep changed cards separate and refuse collisions.
        const auto hash = Sha256Hex(reinterpret_cast<const uint8_t*>(raw.data()), raw.size());
        uint32_t id = 0;
        if (std::from_chars(hash.data(), hash.data() + 8, id, 16).ec != std::errc{} || !id) return false;
        const auto [it, added] = entries.emplace(id, PimGuest{r, hash, id});
        if (added) order.push_back(id);
        else if (it->second.hash != hash) return false;
    }
    return true;
}

// An export may be only part of a phone book. Missing entries never imply deletions.
class GeosExport final : public PimBook {
   public:
    bool Leaves(const PimRecord&) const override { return true; }
    bool Has(uint32_t) const override { return true; }
    bool Keeps(uint32_t) const override { return true; }
    bool Remove(uint32_t, std::string&) override { return false; }
    bool Put(uint32_t, const PimRecord&, uint32_t& id, std::string&, std::string&) override {
        id = 0;
        return true;
    }
    void Take(const PimGuest& guest, PimRecord& local) const override {
        for (const auto& [key, value] : guest.record.fields) local.fields[key] = value;
        for (const auto& [key, value] : guest.record.extras) local.extras[key] = value;
    }

    // Use a distinct source per phone and guest file. Only link records with a stable identity.
    bool Receive(SyncProfile& profile, const std::string& source, PimKind kind,
                 const std::map<uint32_t, PimGuest>& guests, SyncJudge& judge,
                 PimSyncCounts& counts, std::string& error) {
        error.clear();
        if (source.empty() || guests.empty()) return error = "Missing GEOS source or records.", false;
        for (const auto& [id, guest] : guests)
            if (!id || guest.record.kind != kind || guest.hash.empty())
                return error = "Invalid GEOS record.", false;
        const auto scope = "geos/export/" + source + "/" + PimKindName(kind);
        if (!profile.BeginPimChange(error)) return false;
        std::map<uint32_t, PimLink> links;
        for (const auto& link : profile.PimLinks(scope, error)) links.emplace(link.guestId, link);
        if (kind == PimKind::contacts)
            for (const auto& [id, entry] : guests)
                if (links.count(id) && links.at(id).guestHash != entry.hash) {
                    profile.RollBackPimChange();
                    return error = "Ambiguous GEOS contact identity.", false;
                }
        PimSyncCounts staged{};
        if (!error.empty() ||
            !MergePim(profile, kind, PimAction::synchronize, scope, links, guests, *this, judge, staged, error) ||
            !profile.CommitPimChange(error)) {
            profile.RollBackPimChange();
            return false;
        }
        counts = staged;
        return true;
    }
};

}  // namespace frondSync
