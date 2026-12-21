#ifndef FROND_UNIX_LISTENER_H
#define FROND_UNIX_LISTENER_H

// A listening Unix stream socket for the host serial and infrared endpoints. The socket's folder
// must be private unless the caller supplies a mode for the socket itself.

#include "PosixCompat.h"
#include <fcntl.h>
#include <pwd.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <string>

namespace frondUnix {

// Opens a non-blocking listener at path and returns its descriptor, or -1 with the
// reason in error. A leftover socket file with no listener is replaced; anything else at path
// is refused. inode identifies the new socket file for Remove.
inline int Listen(const std::string& path, std::string& error, ino_t& inode, mode_t mode = 0, int backlog = 1) {
    inode = 0;
    sockaddr_un address{};
    if (path.empty() || path[0] != '/' || path.find('\0') != std::string::npos) {
        error = "the socket path must be absolute: " + path;
        return -1;
    }
    if (path.size() >= sizeof(address.sun_path)) {
        error = "the socket path is too long (" + std::to_string(path.size()) + " bytes, at most " +
                std::to_string(sizeof(address.sun_path) - 1) + "): " + path;
        return -1;
    }
    const size_t slash = path.rfind('/');
    if (slash == path.size() - 1) {
        error = "the socket path has no file name: " + path;
        return -1;
    }
    const std::string folder = slash == 0 ? "/" : path.substr(0, slash);
    struct stat info{};
    if (stat(folder.c_str(), &info) != 0) {
        error = "the socket folder " + folder + ": " + strerror(errno);
        return -1;
    }
    if (mode && (!S_ISDIR(info.st_mode) || (info.st_uid != geteuid() && info.st_uid != 0) ||
                 ((info.st_mode & 0022) && !(info.st_mode & S_ISVTX)))) {
        error = "the socket folder " + folder + " must protect socket names from other users";
        return -1;
    }
    if (!mode && (!S_ISDIR(info.st_mode) || info.st_uid != geteuid() || (info.st_mode & 07777) != 0700)) {
        error = "the socket folder " + folder + " must be a folder owned by you with mode 0700";
        return -1;
    }
    // Serialise the stale check and bind with a lock other users cannot open.
    struct StartupLock {
        int fd = -1;
        ~StartupLock() { if (fd >= 0) close(fd); }
    } lock;
    if (mode) {
        const auto uid = geteuid();
        passwd account{}, *found = nullptr;
        char buffer[16384];
        if (getpwuid_r(uid, &account, buffer, sizeof(buffer), &found) != 0 || !found) {
            error = "could not find the home folder for the socket lock";
            return -1;
        }
        const int home = open(account.pw_dir, O_DIRECTORY | O_RDONLY | O_CLOEXEC);
        struct stat owned{};
        if (home >= 0 && fstat(home, &owned) == 0 && owned.st_uid == uid && !(owned.st_mode & 0022))
            lock.fd = openat(home, ".frond-rapi-listener.lock",
                             O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_RDWR | O_CLOEXEC, 0600);
        if (home >= 0) close(home);
        if (lock.fd < 0 || fstat(lock.fd, &owned) != 0 || !S_ISREG(owned.st_mode) ||
            owned.st_uid != uid || (owned.st_mode & 0777) != 0600) {
            error = "could not open the private RAPI socket lock in " + std::string(account.pw_dir);
            return -1;
        }
        if (flock(lock.fd, LOCK_EX | LOCK_NB) != 0) {
            error = "could not lock the RAPI socket startup file: " + std::string(strerror(errno));
            return -1;
        }
    }
    if (lstat(path.c_str(), &info) == 0) {
        if (!S_ISSOCK(info.st_mode)) {
            error = path + " exists and is not a socket";
            return -1;
        }
        if (info.st_uid != geteuid()) {
            error = path + " belongs to another user";
            return -1;
        }
        // A socket someone still listens on is not stale.
        const int probe = frondPosix::Socket(AF_UNIX, SOCK_STREAM | frondPosix::kCloexec | frondPosix::kNonblock, 0);
        address.sun_family = AF_UNIX;
        memcpy(address.sun_path, path.c_str(), path.size() + 1);
        const bool stale = probe >= 0 && connect(probe, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0 &&
                           errno == ECONNREFUSED;
        if (probe >= 0) close(probe);
        if (!stale) {
            error = path + " is in use";
            return -1;
        }
        struct stat current{};
        if (lstat(path.c_str(), &current) != 0 || current.st_dev != info.st_dev || current.st_ino != info.st_ino) {
            error = path + " changed while checking the old socket";
            return -1;
        }
        if (unlink(path.c_str()) != 0) {
            error = "could not remove the old socket " + path + ": " + strerror(errno);
            return -1;
        }
    } else if (errno != ENOENT) {
        error = path + ": " + strerror(errno);
        return -1;
    }
    const int fd = frondPosix::Socket(AF_UNIX, SOCK_STREAM | frondPosix::kNonblock | frondPosix::kCloexec, 0);
    address = {};
    address.sun_family = AF_UNIX;
    memcpy(address.sun_path, path.c_str(), path.size() + 1);
    if (fd < 0 || bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
        error = "could not listen on " + path + ": " + strerror(errno);
        if (fd >= 0) close(fd);
        return -1;
    }
    if ((mode && chmod(path.c_str(), mode) != 0) || listen(fd, backlog) != 0 || lstat(path.c_str(), &info) != 0) {
        error = "could not listen on " + path + ": " + strerror(errno);
        close(fd);
        unlink(path.c_str());
        return -1;
    }
    inode = info.st_ino;
    return fd;
}

// Removes the socket file made by Listen, unless something else has replaced it since.
inline void Remove(const std::string& path, ino_t inode) {
    struct stat info{};
    if (inode && lstat(path.c_str(), &info) == 0 && S_ISSOCK(info.st_mode) && info.st_ino == inode)
        unlink(path.c_str());
}

}  // namespace frondUnix
#endif
