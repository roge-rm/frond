#pragma once

#include "DeviceError.h"
#include "DeviceLink.h"

#include <functional>
#include <map>

namespace frondDevice {

struct ZaurusContact {
    uint32_t id;
    std::map<std::string, std::string> fields;
    std::string raw;
    static void ClearMapped(std::map<std::string, std::string>& fields);
};

// One inbound PC Link connection. Only the session worker calls these.
class ZaurusContacts {
   public:
    ZaurusContacts(ByteLink& link, int timeoutMs) : link(link), timeoutMs(timeoutMs) {}
    Error Open();
    Error Enable(const std::function<bool()>& confirm);
    Result<std::vector<ZaurusContact>> Read(const std::function<bool()>& cancelled);
    bool Usable() const { return live; }
    std::string Fingerprint() const { return fingerprint; }
    Error Close();

   private:
    ByteLink& link;
    int timeoutMs;
    bool live{true}, negotiated{};
    std::string fingerprint;
    std::function<bool()> stop;
    void Check();
    void Transfer(char* bytes, size_t length, bool send);
    void Send(std::string bytes);
    std::string Receive(size_t size);
    uint8_t Header();
    std::string Ask(std::string command, size_t limit);
    void Identify();
    bool Active();
    std::vector<uint32_t> List();
};

}  // namespace frondDevice
