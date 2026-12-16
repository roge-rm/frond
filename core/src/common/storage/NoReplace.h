#ifndef FROND_STORAGE_NO_REPLACE_H
#define FROND_STORAGE_NO_REPLACE_H

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <unistd.h>
#endif
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif

namespace frondStorage {

// Whether renameat2 may be called. Android's app seccomp filter only allows it from Android 11 (API
// 30); before that the call kills the app (SIGSYS), so the fallbacks are used.
inline bool renameNoReplaceAllowed() {
#if defined(__ANDROID__)
    static const bool allowed = [] {
        char value[PROP_VALUE_MAX]{};
        return __system_property_get("ro.build.version.sdk", value) > 0 && std::atoi(value) >= 30;
    }();
    return allowed;
#else
    return true;
#endif
}

#ifndef _WIN32
// Moves `from` to `to` without replacing an existing `to`, for when a hard link was refused with
// `refused`. Both are relative to their folder descriptors (AT_FDCWD for plain paths). Returns 0 or
// an errno and sets `moved` when `from` is gone. Uses renameat2 RENAME_NOREPLACE where it's allowed;
// its ENOSYS and EINVAL are failures. Below Android 11 the last resort is a rename after checking
// `to` is free, which only `soleWriter` callers may use: those holding a lock on the folder or
// writing a private path nothing else writes. Others get `refused` back.
inline int renameNoReplaceAt(int fromDir, const char* from, int toDir, const char* to, bool soleWriter,
                             int refused, bool& moved) {
    moved = false;
#if defined(__linux__) && defined(SYS_renameat2)
    if (renameNoReplaceAllowed()) {
        if (::syscall(SYS_renameat2, fromDir, from, toDir, to, 1u /* RENAME_NOREPLACE */) != 0) return errno;
        moved = true;
        return 0;
    }
#endif
#if defined(__ANDROID__)
    if (soleWriter) {
        struct stat st {};
        if (::fstatat(toDir, to, &st, AT_SYMLINK_NOFOLLOW) == 0) return EEXIST;
        if (errno != ENOENT) return errno;
        if (::renameat(fromDir, from, toDir, to) != 0) return errno;
        moved = true;
        return 0;
    }
#else
    (void)fromDir; (void)from; (void)toDir; (void)to; (void)soleWriter;
#endif
    return refused;
}

// Publishes `from` as `to` without replacing `to`: a hard link, left for the caller to clean up, or
// where Android refuses links, renameNoReplaceAt. Returns 0 or an errno.
inline int publishNoReplace(int fromDir, const char* from, int toDir, const char* to, bool soleWriter,
                            bool& moved) {
    moved = false;
    if (::linkat(fromDir, from, toDir, to, 0) == 0) return 0;
    const int refused = errno;
    if (refused != EPERM && refused != EACCES) return refused;
    return renameNoReplaceAt(fromDir, from, toDir, to, soleWriter, refused, moved);
}
#endif

}  // namespace frondStorage

#endif
