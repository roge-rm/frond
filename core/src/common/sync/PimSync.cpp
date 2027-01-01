#include "PimSync.h"

#include <algorithm>
#include <array>

namespace frondSync {
namespace {

struct DbName {
    PimKind kind;
    const char* classic;
    const char* classicCreator;
    const char* garnet;
    const char* garnetCreator;
};

constexpr std::array<DbName, 4> names{{
    {PimKind::contacts, "AddressDB", "addr", "ContactsDB-PAdd", "PAdd"},
    {PimKind::calendar, "DatebookDB", "date", "CalendarDB-PDat", "PDat"},
    {PimKind::tasks, "ToDoDB", "todo", "TasksDB-PTod", "PTod"},
    {PimKind::memos, "MemoDB", "memo", "MemosDB-PMem", "PMem"},
}};

}  // namespace

std::vector<PalmPimDatabase> SelectPalmPimDatabases(const std::vector<DbInfo>& list) {
    auto find = [&](const char* name, const char* creator) {
        return std::find_if(list.begin(), list.end(), [&](const DbInfo& db) {
            return db.name == name && db.creator == FourCc(creator) && db.type == FourCc("DATA");
        });
    };
    auto writable = [&](const auto& it) {
        return it != list.end() && !(it->attributes & (dbResource | dbReadOnly | dbCopyPrevention));
    };
    std::vector<PalmPimDatabase> out;
    for (const auto& name : names) {
        const auto enhanced = find(name.garnet, name.garnetCreator);
        if (enhanced != list.end()) {
            if (writable(enhanced)) out.push_back({name.kind, PalmPimFormat::garnet, name.garnet});
        } else if (writable(find(name.classic, name.classicCreator))) {
            out.push_back({name.kind, PalmPimFormat::classic, name.classic});
        }
    }
    return out;
}

}  // namespace frondSync
