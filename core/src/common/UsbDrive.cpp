#include "UsbDrive.h"

#include <algorithm>
#include <cstring>
#include <iterator>

namespace {
constexpr uint32_t cbwSignature = 0x43425355, cswSignature = 0x53425355;
constexpr unsigned cbwBytes = 31, cswBytes = 13;

// NBD protocol numbers.
constexpr uint64_t nbdMagic = 0x4e42444d41474943ull, optionMagic = 0x49484156454f5054ull, replyMagic = 0x3e889045565a9ull;
constexpr uint32_t requestMagic = 0x25609513, simpleReplyMagic = 0x67446698;
enum : uint32_t { optExportName = 1, optAbort = 2, optList = 3, optInfo = 6, optGo = 7 };
enum : uint32_t { repAck = 1, repServer = 2, repInfo = 3, errUnsupported = 0x80000001, errInvalid = 0x80000003,
                  errUnknown = 0x80000006 };
enum : uint16_t { cmdRead = 0, cmdWrite = 1, cmdDisconnect = 2, cmdFlush = 3 };
constexpr uint16_t exportFlags = 1 | 4;  // flags valid, takes flushes
constexpr uint32_t nbdIo = 5, nbdInvalid = 22, nbdNoSpace = 28, nbdPermission = 1;
constexpr size_t requestBytes = 28, optionHeader = 16, maxOption = 4096;

void put(std::vector<uint8_t>& to, uint64_t value, unsigned bytes) {
    while (bytes--) to.push_back(uint8_t(value >> (8 * bytes)));
}
uint64_t get(const uint8_t* from, unsigned bytes) {
    uint64_t value = 0;
    while (bytes--) value = value << 8 | *from++;
    return value;
}
void putLe32(uint8_t* to, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) to[i] = uint8_t(value >> (8 * i));
}
uint32_t getLe32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24; }

std::string trimmed(const uint8_t* bytes, size_t size) {
    std::string text;
    for (size_t i = 0; i < size; ++i) text += bytes[i] >= 0x20 && bytes[i] < 0x7f ? char(bytes[i]) : ' ';
    while (!text.empty() && text.back() == ' ') text.pop_back();
    return text;
}
}  // namespace

void UsbDrive::Start(uint64_t at, unsigned count) {
    Stop();
    now = at;
    running = true;
    luns.assign(std::clamp(count, 1u, maxLuns), {});
    identify = true;
    identifying = 0;
    wakeAt = now + settleNs;
}

void UsbDrive::Stop() {
    running = failed = identify = probing = false;
    probeRetries = 0;
    stage = Stage::idle;
    orphan = false;
    for (auto& one : luns) one.ready = false;
    exported = -1;  // the client has to connect again, the disk may be another one
    if (request.active && payload.size() >= (request.type == cmdWrite ? request.length : 0)) Finish(nbdIo);
    wakeAt = UINT64_MAX;
}

void UsbDrive::Command(Purpose what, unsigned which, uint64_t sector, unsigned sectors) {
    uint8_t cdb[10]{};
    unsigned size = 6;
    bool input = true;
    dataLength = 0;
    switch (what) {
        case Purpose::inquiry: cdb[0] = 0x12; cdb[4] = 36; dataLength = 36; break;
        case Purpose::ready: break;
        case Purpose::capacity: cdb[0] = 0x25; size = 10; dataLength = 8; break;
        case Purpose::sense: cdb[0] = 0x03; cdb[4] = 18; dataLength = 18; break;
        case Purpose::read: cdb[0] = 0x28; size = 10; dataLength = sectors * sectorSize; break;
        case Purpose::write: cdb[0] = 0x2a; size = 10; dataLength = sectors * sectorSize; input = false; break;
        case Purpose::flush: cdb[0] = 0x35; size = 10; break;
    }
    if (what == Purpose::read || what == Purpose::write) {
        for (unsigned i = 0; i < 4; ++i) cdb[2 + i] = uint8_t(sector >> (24 - 8 * i));
        cdb[7] = uint8_t(sectors >> 8);
        cdb[8] = uint8_t(sectors);
        commandSector = sector;
        commandSectors = sectors;
    }
    cbw = {};
    putLe32(&cbw[0], cbwSignature);
    putLe32(&cbw[4], ++tag);
    putLe32(&cbw[8], dataLength);
    cbw[12] = dataLength && input ? 0x80 : 0;
    cbw[13] = uint8_t(which);
    cbw[14] = uint8_t(size);
    std::memcpy(&cbw[15], cdb, size);
    purpose = what;
    lun = which;
    data.clear();
    if (what == Purpose::write)
        data.assign(payload.begin() + request.done, payload.begin() + request.done + dataLength);
    moved = 0;
    stage = Stage::command;
    deadline = now + timeoutNs;
}

bool UsbDrive::OutPacket(uint8_t* packet, unsigned mps, unsigned& size, uint64_t at) {
    now = at;
    if (stage == Stage::command) {
        size = cbwBytes;
        std::memcpy(packet, cbw.data(), size);
        stage = !dataLength ? Stage::status : cbw[12] ? Stage::dataIn : Stage::dataOut;
        return true;
    }
    if (stage != Stage::dataOut) return false;
    size = std::min<unsigned>(mps, dataLength - moved);
    std::memcpy(packet, data.data() + moved, size);
    moved += size;
    if (moved == dataLength) stage = Stage::status;
    return true;
}

void UsbDrive::Stalled() {
    // The device ends a data stage it can't fill with a halt, then gives the status.
    if (stage == Stage::dataIn || stage == Stage::dataOut) stage = Stage::status;
}

void UsbDrive::InPacket(const uint8_t* bytes, unsigned size, unsigned mps) {
    const bool status = size == cswBytes && getLe32(bytes) == cswSignature && getLe32(bytes + 4) == tag;
    if (stage == Stage::dataIn && !(status && dataLength - data.size() != cswBytes)) {
        if (size > dataLength - data.size()) { failed = true; return; }
        data.insert(data.end(), bytes, bytes + size);
        if (data.size() == dataLength || size < mps) stage = Stage::status;
        return;
    }
    if (!WantIn()) return;
    if (stage == Stage::status && !size) return;  // an empty packet that ended the data
    if (!status || bytes[12] > 1) { failed = true; return; }
    stage = Stage::idle;
    const bool whole = purpose == Purpose::write ? !getLe32(bytes + 8) : data.size() == dataLength;
    Complete(!bytes[12] && (whole || purpose == Purpose::inquiry || purpose == Purpose::sense));
}

void UsbDrive::Complete(bool ok) {
    if (orphan) {
        orphan = false;
        return;
    }
    if (purpose == Purpose::sense) {
        const unsigned key = ok && data.size() > 2 ? data[2] & 15 : 0, code = data.size() > 12 ? data[12] : 0;
        const bool again = key == 6 || (key == 2 && code == 4);
        if (probing) {
            luns[lun].unsupported = false;  // the disk was changed or taken out
            // No card or not spun up yet: look again later.
            if (again && ++probeRetries < 8) wakeAt = now + retryNs;
            else {
                probeRetries = 0;
                ++identifying;
            }
            return;
        }
        if (key == 6 || (key == 2 && code == 0x3a)) {
            // The disk was changed or taken out.
            luns[lun].ready = false;
            exported = -1;
            wakeAt = now + pollNs;
            return Finish(nbdIo);
        }
        if (again && ++retries < 8) {
            request.retryAt = now + retryNs;  // ServiceClient sends the chunk again
            return;
        }
        if (failedPurpose == Purpose::flush && key == 5) return Finish(0);  // has no cache
        return Finish(key == 7 ? nbdPermission : nbdIo);
    }
    if (!ok) {
        failedPurpose = purpose;
        return Command(Purpose::sense, lun);
    }
    auto& one = luns[lun];
    switch (purpose) {
        case Purpose::inquiry:
            one.name = data.size() >= 32 ? trimmed(&data[8], 24) : "";
            return Command(Purpose::ready, lun);
        case Purpose::ready:
            if (!one.unsupported) return Command(Purpose::capacity, lun);
            probeRetries = 0;
            ++identifying;
            return;
        case Purpose::capacity:
            probeRetries = 0;
            ++identifying;
            if (get(&data[4], 4) != sectorSize) {
                one.unsupported = true;
                messages.push_back("usb drive: LUN " + std::to_string(lun) + " has an unsupported sector size");
                return;
            }
            one.sectors = get(&data[0], 4) + 1;
            one.ready = true;
            messages.push_back("usb drive: LUN " + std::to_string(lun) + " " + one.name + ", " +
                               std::to_string(one.sectors) + " sectors");
            return;
        case Purpose::read:
            payload.insert(payload.end(), data.begin(), data.end());
            [[fallthrough]];
        case Purpose::write:
            request.done += commandSectors * sectorSize;
            retries = 0;
            return NextChunk();
        case Purpose::flush: return Finish(0);
        case Purpose::sense: return;
    }
}

// Asks each LUN that isn't ready what it is.
void UsbDrive::Identify() {
    while (identifying < luns.size() && luns[identifying].ready) ++identifying;
    if (identifying < luns.size()) {
        probing = true;
        return Command(luns[identifying].unsupported ? Purpose::ready : Purpose::inquiry, identifying);
    }
    identify = false;
    wakeAt = now + pollNs;
}

void UsbDrive::NextChunk() {
    probing = false;
    if (request.type == cmdFlush) return Command(Purpose::flush, unsigned(exported));
    const uint32_t left = request.length - request.done;
    if (!left) return Finish(0);
    Command(request.type == cmdRead ? Purpose::read : Purpose::write, unsigned(exported),
            (request.offset + request.done) / sectorSize, std::min<uint32_t>(left / sectorSize, chunkSectors));
}

void UsbDrive::Finish(uint32_t error) {
    put(out, simpleReplyMagic, 4);
    put(out, error, 4);
    out.insert(out.end(), request.handle.begin(), request.handle.end());
    if (!error && request.type == cmdRead) out.insert(out.end(), payload.begin(), payload.end());
    request = {};
    payload.clear();
    retries = 0;
}

void UsbDrive::Flush() {
    while (outSent < out.size()) {
        const size_t size = std::min(out.size() - outSent, link.sendSpace());
        const size_t sent = size ? link.send(out.data() + outSent, size) : 0;
        if (!sent) return;
        outSent += sent;
    }
    out.clear();
    outSent = 0;
}

// Brings `in` up to size bytes, never past them.
bool UsbDrive::Take(size_t size) {
    while (in.size() < size) {
        uint8_t buffer[4096];
        const size_t got = link.receive(buffer, std::min(sizeof(buffer), size - in.size()));
        if (!got) return false;
        in.insert(in.end(), buffer, buffer + got);
    }
    return true;
}

int UsbDrive::FindExport(const std::string& name) const {
    for (size_t i = 0; i < luns.size(); ++i)
        if (luns[i].ready && (name.empty() || name == std::to_string(i))) return int(i);
    return -1;
}

void UsbDrive::OptionReply(uint32_t option, uint32_t type, const std::vector<uint8_t>& body) {
    put(out, replyMagic, 8);
    put(out, option, 4);
    put(out, type, 4);
    put(out, body.size(), 4);
    out.insert(out.end(), body.begin(), body.end());
}

void UsbDrive::Option(uint32_t option, uint32_t length) {
    const uint8_t* body = in.data() + optionHeader;
    switch (option) {
        case optExportName: {
            exported = FindExport(std::string(body, body + length));
            if (exported < 0) { state = Client::closed; return; }  // this option has no error reply
            put(out, luns[exported].sectors * sectorSize, 8);
            put(out, exportFlags, 2);
            if (!noZeroes) out.insert(out.end(), 124, 0);
            state = Client::transmission;
            return;
        }
        case optAbort:
            OptionReply(option, repAck);
            state = Client::closed;
            return;
        case optList:
            for (size_t i = 0; i < luns.size(); ++i) {
                if (!luns[i].ready) continue;
                const std::string name = std::to_string(i);
                std::vector<uint8_t> server;
                put(server, name.size(), 4);
                server.insert(server.end(), name.begin(), name.end());
                OptionReply(option, repServer, server);
            }
            return OptionReply(option, repAck);
        case optInfo:
        case optGo: {
            const uint64_t nameLength = length >= 4 ? get(body, 4) : 0;
            if (length < 6 || nameLength > length - 6) return OptionReply(option, errInvalid);
            const int which = FindExport(std::string(body + 4, body + 4 + nameLength));
            if (which < 0) return OptionReply(option, errUnknown);
            std::vector<uint8_t> info;
            put(info, 0, 2);  // NBD_INFO_EXPORT
            put(info, luns[which].sectors * sectorSize, 8);
            put(info, exportFlags, 2);
            OptionReply(option, repInfo, info);
            info.clear();
            put(info, 3, 2);  // NBD_INFO_BLOCK_SIZE: smallest, preferred, largest
            put(info, sectorSize, 4);
            put(info, 4096, 4);
            put(info, maxRequest, 4);
            OptionReply(option, repInfo, info);
            OptionReply(option, repAck);
            if (option == optGo) {
                exported = which;
                state = Client::transmission;
            }
            return;
        }
        default: return OptionReply(option, errUnsupported);
    }
}

// Another client, or none. A command already on the bus still ends by itself.
void UsbDrive::SetClient(uint64_t number) {
    orphan = stage != Stage::idle && !probing;
    peer = number;
    in.clear();
    out.clear();
    outSent = 0;
    payload.clear();
    request = {};
    retries = 0;
    exported = -1;
    noZeroes = false;
    state = peer ? Client::greeting : Client::none;
}

void UsbDrive::ServiceClient() {
    if (const uint64_t current = link.peer(); current != peer) SetClient(current);
    Flush();
    while (out.size() < 65536) {
        switch (state) {
            case Client::none: return;
            case Client::greeting:
                if (identify || FindExport("") < 0) return;
                put(out, nbdMagic, 8);
                put(out, optionMagic, 8);
                put(out, 3, 2);  // fixed newstyle, no zeroes
                state = Client::flags;
                break;
            case Client::flags:
                if (!Take(4)) return Flush();
                noZeroes = in[3] & 2;
                in.clear();
                state = Client::options;
                break;
            case Client::options: {
                if (!Take(optionHeader)) return Flush();
                const uint32_t length = uint32_t(get(&in[12], 4));
                if (get(&in[0], 8) != optionMagic || length > maxOption) { state = Client::closed; break; }
                if (!Take(optionHeader + length)) return Flush();
                Option(uint32_t(get(&in[8], 4)), length);
                in.clear();
                break;
            }
            case Client::transmission: {
                if (!request.active) {
                    if (!Take(requestBytes)) return Flush();
                    if (get(&in[0], 4) != requestMagic) { state = Client::closed; break; }
                    request.active = true;
                    request.type = uint16_t(get(&in[6], 2));
                    std::copy_n(&in[8], 8, request.handle.begin());
                    request.offset = get(&in[16], 8);
                    request.length = uint32_t(get(&in[24], 4));
                    in.clear();
                    if (request.type == cmdDisconnect || (request.type == cmdWrite && request.length > maxRequest)) {
                        request = {};
                        state = Client::closed;
                        break;
                    }
                }
                const uint32_t wanted = request.type == cmdWrite ? request.length : 0;
                if (payload.size() < wanted) {
                    if (!Take(std::min<size_t>(wanted - payload.size(), 4096))) return Flush();
                    payload.insert(payload.end(), in.begin(), in.end());
                    in.clear();
                    break;
                }
                if (!running || exported < 0 || !luns[exported].ready) { Finish(nbdIo); break; }
                if (stage != Stage::idle || now < request.retryAt) return Flush();  // the bus is busy, or the disk is
                const uint64_t size = luns[exported].sectors * sectorSize;
                if (request.type != cmdFlush &&
                    (request.type > cmdWrite || request.offset % sectorSize || request.length % sectorSize ||
                     request.length > maxRequest || request.offset > size)) { Finish(nbdInvalid); break; }
                if (request.type != cmdFlush && request.length > size - request.offset) {
                    Finish(request.type == cmdWrite ? nbdNoSpace : nbdInvalid);
                    break;
                }
                request.retryAt = 0;
                NextChunk();
                if (request.active) return Flush();
                break;
            }
            case Client::closed:
                // The link has no way to hang up; the client closes when it reads nothing more.
                if (uint8_t rest[256]; !link.receive(rest, sizeof(rest))) return Flush();
                break;
        }
    }
    Flush();
}

void UsbDrive::Service(uint64_t at) {
    now = at;
    if (stage != Stage::idle && now >= deadline) {
        messages.push_back("usb drive: a command timed out");
        failed = true;
        return;
    }
    if (running && stage == Stage::idle && !request.active && now >= wakeAt) {
        if (!identify && std::any_of(luns.begin(), luns.end(), [](const Lun& one) { return !one.ready; })) {
            identify = true;
            identifying = 0;
        }
        if (identify) Identify();
        else wakeAt = UINT64_MAX;
    }
    ServiceClient();
}

uint64_t UsbDrive::NextWake() const {
    if (stage != Stage::idle) return deadline;
    if (!running) return UINT64_MAX;
    if (request.active) return request.retryAt ? request.retryAt : UINT64_MAX;
    return wakeAt;
}

bool UsbDrive::ClientWaiting() const {
    if (link.peer() != peer) return true;
    if (!out.empty() && link.sendSpace()) return true;
    if (state == Client::none || state == Client::greeting) return false;
    if (request.active && (stage != Stage::idle || request.retryAt)) return false;
    // A request that came while a disk was being looked at starts once that ends.
    if (request.active && out.size() < 65536 && (request.type != cmdWrite || payload.size() == request.length)) return true;
    return link.pending();
}
