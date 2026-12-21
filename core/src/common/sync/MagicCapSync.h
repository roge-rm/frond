#pragma once

#include <functional>

#include "PimSync.h"
#include "SyncManager.h"
#include "magiccap/Link.h"

namespace frondSync {

using MagicCapExchange = std::function<bool(const std::function<bool(MagicCap::Link&)>&,
                                            MagicCap::Link::Reply&, std::string&)>;

// Hold a guest checkpoint during this call and restore it on failure.
bool SyncMagicCap(const SyncOptions& options, const std::string& communicator, const Bytes& owner,
                  const MagicCapExchange& exchange, PimSyncCounts& counts, std::string& error,
                  std::string& checkpoint);

}  // namespace frondSync
