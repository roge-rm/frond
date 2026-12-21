#ifndef FROND_NEWTON_DOCK_SERVICES_H
#define FROND_NEWTON_DOCK_SERVICES_H

#include <filesystem>
#include <functional>

#include "DockProtocol.h"

namespace frondNewton {

enum class DockAction { install, applications, remove, backup, restore, notes, names, dates, sync };

struct DockJob {
    DockAction action;
    std::filesystem::path path;
    std::string package;
};

struct DockJobResult {
    bool ok{};
    std::string message;
};

bool ChangesNewton(DockAction action);
bool SelectSyncStore(DockProtocol& dock, std::vector<Bytes>& soups, uint32_t& signature);
using DockProgress = std::function<void(unsigned, unsigned)>;
DockJobResult RunDockJob(frondSync::SyncStream& wire, const DockJob& job, const DockProgress& progress = {});

}  // namespace frondNewton
#endif
