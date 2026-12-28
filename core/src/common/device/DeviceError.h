#ifndef FROND_DEVICE_ERROR_H
#define FROND_DEVICE_ERROR_H

// The one error every device call answers with, whatever the handheld.

#include <cstdint>
#include <string>
#include <utility>

namespace frondDevice {

enum class ErrorCode {
    none,
    disconnected,  // the link went, or the session isn't usable any more
    busy,          // in use on the device, or another call is running
    locked,        // a password or a card's lock
    refused,       // not allowed: a read-only session or file, or a name the device can't take
    unsupported,
    timedOut,  // no progress for the idle limit, or a job's deadline
    badData,
    cancelled,  // by Cancel, by the caller's own callback, or by a job's before-first-write hook
    changed,    // the card was swapped, or a preview no longer matches
    notFound,
    alreadyExists,
    noSpace,
    incomplete,  // part of it was done; the value or the path says which
    uncertain,   // the device was asked to change something and never confirmed it
    failed       // anything else, see native
};

const char* ErrorCodeName(ErrorCode code);

struct Error {
    ErrorCode code{ErrorCode::none};
    std::string path{};     // what it was about, as the caller writes paths; empty for the session
    int32_t native{0};      // the device's own code, 0 with none
    bool retrySafe{true};   // the same call can be made again: nothing changed, or repeating it comes to the same
    std::string message{};  // a sentence for the user
    bool ok() const { return code == ErrorCode::none; }
};

// A value and how it went. With incomplete, value holds what did arrive.
template <class T>
struct Result {
    Error error;
    T value{};
    bool ok() const { return error.ok(); }
};

}  // namespace frondDevice

#endif
