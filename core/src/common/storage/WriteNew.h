#ifndef FROND_STORAGE_WRITE_NEW_H
#define FROND_STORAGE_WRITE_NEW_H

#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <system_error>

#include <fcntl.h>
#include <unistd.h>

#include "storage/Io.h"
#include "storage/NoReplace.h"

namespace frondStorage {

// Writes a whole file under a temporary name, then gives it its own. Fails if the output already exists.
inline bool writeNewFile(const std::filesystem::path& output, const char* prefix, const uint8_t* data, size_t size,
                         [[maybe_unused]] bool soleWriter = true) {
    const auto folder = folderOf(output);
    std::filesystem::path temporary;
    if (!createTemp(folder, prefix, temporary)) return false;
    bool complete;
    {
        Fd file(::open(temporary.c_str(), O_WRONLY | O_CLOEXEC));
        complete = file.fd >= 0 && writeAllAt(file.fd, data, size, 0) &&
                   fsync(file.fd) == 0;
    }
    // On Android the output is a fresh path in the app's own files that nothing else writes, so a
    // checked rename is safe where links and renameat2 are both refused (Android before 11).
    std::error_code error;
#ifdef _WIN32
    if (complete) std::filesystem::create_hard_link(temporary, output, error);
#else
    bool moved = false;
    if (complete)
        if (const int failed = publishNoReplace(AT_FDCWD, temporary.c_str(), AT_FDCWD, output.c_str(), soleWriter, moved))
            error = std::error_code(failed, std::generic_category());
#endif
    removePath(temporary);
    if (complete && !error) syncDir(folder);
    return complete && !error;
}

}  // namespace frondStorage

#endif
