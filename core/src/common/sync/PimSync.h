#ifndef FROND_SYNC_PIM_SYNC_H
#define FROND_SYNC_PIM_SYNC_H

#include "Dlp.h"
#include "SyncStore.h"

namespace frondSync {

struct PimSyncCounts {
    unsigned downloaded{0}, uploaded{0}, deleted{0}, archived{0}, conflicts{0};
};

struct PalmPimDatabase {
    PimKind kind;
    PalmPimFormat format;
    std::string name;
};

std::vector<PalmPimDatabase> SelectPalmPimDatabases(const std::vector<DbInfo>& list);

}  // namespace frondSync

#endif
