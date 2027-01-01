#ifndef FROND_ZAURUS_PC_LINK_FILES_H
#define FROND_ZAURUS_PC_LINK_FILES_H

#include "DeviceError.h"
#include "DeviceFiles.h"

#include <stdexcept>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace zaurusPcLink {

// The USB network transport supplies a connected stream. Each call transfers all bytes or throws.
class Stream {
   public:
    virtual ~Stream() = default;
    virtual void CheckCancelled() {}
    virtual void Send(const uint8_t* bytes, size_t size) = 0;
    virtual void Receive(uint8_t* bytes, size_t size) = 0;
};

struct Failure : std::runtime_error {
    Failure(frondDevice::ErrorCode code, const std::string& message) : std::runtime_error(message), code(code) {}
    frondDevice::ErrorCode code;
    std::string temporary;
};

struct Entry {
    std::string name;
    bool directory;
    uint64_t size{0};
};

struct RemovableVolumes {
    bool sd;
    bool cf;
    bool mainMemory{false};
    bool jacketCf{false};
    bool internalDisk{false};

    // Filter the actual root listing to known volume names on any model.
    bool Contains(const std::string& id) const;
    static RemovableVolumes Discover() { return {true, true, true, true, true}; }
};

// A guest session on the stock Samba share, rooted on Internal Disk or the inserted cards.
class Client {
   public:
    explicit Client(Stream& stream, std::optional<RemovableVolumes> cards = std::nullopt,
                    bool readOnly = false);
    ~Client();

    enum class Listing { browse, complete };
    std::vector<Entry> List(const std::string& remote, Listing policy = Listing::browse);
    void Send(const std::string& remote, const frondDevice::Source& source);
    void Receive(const std::string& remote, const frondDevice::Sink& target);
    void MakeFolder(const std::string& remote);
    void Rename(const std::string& from, const std::string& to);
    void Remove(const std::string& remote, bool folder);
    // True if the final change may have reached the guest without a confirmed reply.
    bool Publishing() const;

    void Send(const std::string& remote, FILE* source);
    void Receive(const std::string& remote, FILE* target);

   private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace zaurusPcLink
#endif
