#pragma once

#include "SessionIo.h"
#include "storage/WriteNew.h"

namespace frond::nokiaGeos {

enum class BackupTarget { invalid, create, replace };

// The save dialog confirms replacement. Keep new paths exclusive throughout the transfer.
inline BackupTarget backupTarget(const std::filesystem::path& path) {
    std::error_code error;
    if (!path.is_absolute() || !std::filesystem::is_directory(path.parent_path(), error))
        return BackupTarget::invalid;
    const auto target = std::filesystem::symlink_status(path, error);
    if (target.type() == std::filesystem::file_type::not_found) return BackupTarget::create;
    return std::filesystem::is_regular_file(target) ? BackupTarget::replace : BackupTarget::invalid;
}

inline bool publishBackup(const std::filesystem::path& path, BackupTarget target, const void* data, size_t size) {
    if (!data || !size) return false;
    if (target == BackupTarget::replace) return frondSession::writeAtomicFrond(path, data, size);
    return target == BackupTarget::create &&
           frondStorage::writeNewFile(path, "pccom-backup", static_cast<const uint8_t*>(data), size, false);
}

}
