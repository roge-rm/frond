#ifndef FROND_SYNC_PSION_SYNC_JOURNAL_H
#define FROND_SYNC_PSION_SYNC_JOURNAL_H

// What a Psion sync writes down beside its copies before it changes the Psion. The profile forgets a sync that
// didn't end, but the Psion may hold what it wrote, so the next one needs the links that go with that file.
// For PsionSync.cpp only.

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "SyncStore.h"

namespace frondPlp {

struct PsionSyncJournal {
    // How far the new file got: its delete or rename was asked for, or the old file was being put back.
    enum class Step { none, deleting, renaming, unsure };
    using Links = std::vector<std::pair<std::string, frondSync::PimLink>>;  // each with its scope
    struct File {
        std::string path;
        Step step{Step::none};
        bool behind{false};  // an earlier sync that stopped had changed this file
        bool aside{false};   // the copy from before the first of those is put aside
        std::string was, made;  // hashes of the file as found and as written, empty when there's nothing to write
        int64_t madeNext{0};    // the next id in the file as written: ids only grow
        Links base, next;       // what the profile has to know for the file as found and as written
        bool Changed() const { return behind || step != Step::none; }
    };
    std::string id;
    File contacts, agenda;

    std::string Text() const {
        std::ostringstream out;
        out << "frond-psion-sync 1\nid " << id << "\n";
        for (const File* f : {&contacts, &agenda}) {
            out << "file " << int(f->step) << " " << f->behind << " " << f->aside << " " << f->madeNext << " " << Or(f->was)
                << " " << Or(f->made) << " " << f->path << "\n";
            for (const auto* links : {&f->base, &f->next})
                for (const auto& [scope, l] : *links)
                    out << (links == &f->base ? "base " : "next ") << l.guestId << " " << l.recordId << " " << l.revision
                        << " " << Or(l.guestHash) << " " << scope << "\n";
        }
        out << "end\n";
        return out.str();
    }
    bool Load(const std::filesystem::path& path) {
        std::ifstream in(path, std::ios::binary);
        std::string line, word;
        if (!std::getline(in, line) || line != "frond-psion-sync 1") return false;
        File* f = nullptr;
        while (std::getline(in, line)) {
            std::istringstream s(line);
            s >> word;
            if (word == "end") return f == &agenda;
            if (word == "id") {
                s >> id;
            } else if (word == "file") {
                f = f ? &agenda : &contacts;
                int step = 0;
                s >> step >> f->behind >> f->aside >> f->madeNext >> f->was >> f->made;
                if (!s || step < 0 || step > int(Step::unsure)) return false;
                f->step = Step(step);
                for (auto* h : {&f->was, &f->made})
                    if (*h == "-") h->clear();
                f->path = Rest(s);
            } else if (f && (word == "base" || word == "next")) {
                frondSync::PimLink l;
                s >> l.guestId >> l.recordId >> l.revision >> l.guestHash;
                if (!s) return false;
                if (l.guestHash == "-") l.guestHash.clear();
                (word == "base" ? f->base : f->next).push_back({Rest(s), l});
            } else {
                return false;
            }
        }
        return false;
    }

   private:
    static std::string Or(const std::string& s) { return s.empty() ? "-" : s; }
    static std::string Rest(std::istringstream& s) {
        std::string rest;
        if (s.get() == ' ') std::getline(s, rest);
        return rest;
    }
};

}  // namespace frondPlp

#endif
