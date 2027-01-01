#include "DlpVfs.h"

#include <algorithm>
#include <cstring>

namespace frondSync {

namespace {

uint16_t Get16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
uint32_t Get32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

struct Out {
    Bytes b;
    Out& U8(uint8_t v) { return b.push_back(v), *this; }
    Out& U16(uint16_t v) { return U8(uint8_t(v >> 8)).U8(uint8_t(v)); }
    Out& U32(uint32_t v) { return U16(uint16_t(v >> 16)).U16(uint16_t(v)); }
    Out& Cstr(const std::string& s) { return b.insert(b.end(), s.begin(), s.end()), U8(0); }
    Out& Time(uint32_t palm) {
        if (!palm) return U32(0).U32(0);
        int y, mo, d, h, mi, s;
        PalmTimeParts(palm, y, mo, d, h, mi, s);
        return U16(uint16_t(y)).U8(uint8_t(mo)).U8(uint8_t(d)).U8(uint8_t(h)).U8(uint8_t(mi)).U8(uint8_t(s)).U8(0);
    }
};

// Text up to its zero, which has to be there.
bool Text(const Bytes& from, size_t at, std::string& out) {
    const auto start = from.begin() + long(std::min(at, from.size()));
    const auto end = std::find(start, from.end(), uint8_t(0));
    out.assign(start, end);
    return end != from.end();
}

}  // namespace

int DlpVfs::Ask(uint8_t function, const Bytes& request, Bytes& answer, size_t least) {
    std::vector<DlpArg> args, reply;
    if (!request.empty()) args.push_back({0x20, request});
    const int rc = dlp.Call(function, args, reply);
    if (rc) return rc;
    for (auto& a : reply)
        if (a.id == 0x20) {
            answer = std::move(a.data);
            return answer.size() < least ? dlpGarbled : 0;
        }
    answer.clear();
    return least ? dlpGarbled : 0;
}

int DlpVfs::Do(uint8_t function, const Bytes& request) {
    Bytes answer;
    return Ask(function, request, answer, 0);
}

int DlpVfs::SetDbInfo(uint8_t handle, const DbChange& change) {
    Out o;
    o.U8(handle).U8(0).U16(0).U16(0).U16(0xffff);
    o.Time(change.created).Time(change.modified).Time(change.backedUp).U32(0).U32(0);
    if (!change.name.empty()) o.Cstr(change.name);
    return Do(dlpSetDBInfo, o.b);
}

int DlpVfs::CardStrings(uint16_t slot, std::vector<std::string>& out) {
    Bytes a;
    out.clear();
    const int rc = Ask(dlpExpCardInfo, Out().U16(slot).b, a, 8);
    if (rc) return rc;
    size_t at = 8;
    for (unsigned i = 0; i < a[4]; ++i) {
        std::string text;
        if (!Text(a, at, text)) return dlpGarbled;
        at += text.size() + 1;
        out.push_back(std::move(text));
    }
    return 0;
}

int DlpVfs::Refs(uint8_t function, std::vector<uint16_t>& out) {
    Bytes a;
    out.clear();
    const int rc = Ask(function, {}, a, 2);
    if (rc) return rc;
    const size_t count = Get16(a.data());
    if (count > 64 || a.size() < 2 + 2 * count) return dlpGarbled;
    for (size_t i = 0; i < count; ++i) out.push_back(Get16(&a[2 + 2 * i]));
    return 0;
}
int DlpVfs::Slots(std::vector<uint16_t>& out) { return Refs(dlpExpSlotEnumerate, out); }
int DlpVfs::Volumes(std::vector<uint16_t>& out) { return Refs(dlpVfsVolumeEnumerate, out); }

int DlpVfs::Info(uint16_t volume, VfsVolumeInfo& out) {
    if (!link.Send(DlpRequest(dlpVfsVolumeInfo, {{0x20, Out().U16(volume).b}}))) return -1;
    Bytes reply;
    if (!link.Receive(reply, timeoutMs)) return -1;
    // The T|X answers this one as if it were dlpVfsVolumeSize.
    uint16_t error = 0;
    std::vector<DlpArg> args;
    if (!DlpParseResponse(reply, dlpVfsVolumeInfo, error, args) && !DlpParseResponse(reply, dlpVfsVolumeSize, error, args)) return -1;
    if (error) return error;
    if (args.empty() || args[0].data.size() < 24) return dlpGarbled;
    const Bytes& a = args[0].data;
    out.attributes = Get32(&a[0]), out.fsType = Get32(&a[4]), out.fsCreator = Get32(&a[8]), out.mountClass = Get32(&a[12]);
    out.slotLibrary = Get16(&a[16]), out.slot = Get16(&a[18]), out.mediaType = Get32(&a[20]);
    return 0;
}

int DlpVfs::Label(uint16_t volume, std::string& out) {
    Bytes a;
    const int rc = Ask(dlpVfsVolumeGetLabel, Out().U16(volume).b, a, 1);
    if (rc) return rc;
    return Text(a, 0, out) ? 0 : dlpGarbled;
}

int DlpVfs::Size(uint16_t volume, uint32_t& used, uint32_t& total) {
    Bytes a;
    const int rc = Ask(dlpVfsVolumeSize, Out().U16(volume).b, a, 8);
    if (rc) return rc;
    used = Get32(&a[0]), total = Get32(&a[4]);
    return 0;
}

int DlpVfs::Create(uint16_t volume, const std::string& path) { return Do(dlpVfsFileCreate, Out().U16(volume).Cstr(path).b); }

int DlpVfs::Open(uint16_t volume, uint16_t mode, const std::string& path, uint32_t& file) {
    Bytes a;
    const int rc = Ask(dlpVfsFileOpen, Out().U16(volume).U16(mode).Cstr(path).b, a, 4);
    if (!rc) file = Get32(a.data());
    return rc;
}

int DlpVfs::Close(uint32_t file) { return Do(dlpVfsFileClose, Out().U32(file).b); }
int DlpVfs::Delete(uint16_t volume, const std::string& path) { return Do(dlpVfsFileDelete, Out().U16(volume).Cstr(path).b); }
int DlpVfs::Rename(uint16_t volume, const std::string& path, const std::string& name) {
    return Do(dlpVfsFileRename, Out().U16(volume).U16(2).Cstr(path).Cstr(name).b);
}
int DlpVfs::MakeFolder(uint16_t volume, const std::string& path) { return Do(dlpVfsDirCreate, Out().U16(volume).Cstr(path).b); }

int DlpVfs::Number(uint8_t function, uint32_t file, uint32_t& out) {
    Bytes a;
    const int rc = Ask(function, Out().U32(file).b, a, 4);
    if (!rc) out = Get32(a.data());
    return rc;
}
int DlpVfs::Attributes(uint32_t file, uint32_t& out) { return Number(dlpVfsFileGetAttributes, file, out); }
int DlpVfs::FileSize(uint32_t file, uint32_t& out) { return Number(dlpVfsFileSize, file, out); }
int DlpVfs::SetAttributes(uint32_t file, uint32_t attributes) {
    return Do(dlpVfsFileSetAttributes, Out().U32(file).U32(attributes).b);
}

int DlpVfs::Date(uint32_t file, uint16_t which, uint32_t& palm) {
    Bytes a;
    const int rc = Ask(dlpVfsFileGetDate, Out().U32(file).U16(which).b, a, 4);
    if (!rc) palm = Get32(a.data());
    return rc;
}
int DlpVfs::SetDate(uint32_t file, uint16_t which, uint32_t palm) {
    return Do(dlpVfsFileSetDate, Out().U32(file).U16(which).U32(palm).b);
}

int DlpVfs::Read(uint32_t file, uint32_t size, Bytes& out) {
    out.clear();
    if (!size) return 0;
    Bytes a;
    const int rc = Ask(dlpVfsFileRead, Out().U32(file).U32(size).b, a, 4);
    if (rc) return rc;
    // The answer says how much follows, in messages of their own with no DLP header.
    const uint32_t count = Get32(a.data());
    if (count > size) return dlpGarbled;
    while (out.size() < count) {
        Bytes part;
        if (!link.Receive(part, timeoutMs)) return -1;
        if (part.empty() || part.size() > count - out.size()) return dlpGarbled;
        out.insert(out.end(), part.begin(), part.end());
    }
    return 0;
}

int DlpVfs::Memory(uint8_t card, DlpCardInfo& out) {
    Bytes a;
    const int rc = Ask(dlpReadStorageInfo, {card, 0}, a, 30);
    if (rc) return rc;
    const uint8_t* p = a.data() + 4;
    const size_t name = p[24], maker = p[25];
    if (!a[3] || p[0] < 26 + name + maker || p[0] > a.size() - 4) return dlpGarbled;
    out = {};
    out.version = Get16(p + 2);
    out.romSize = Get32(p + 12), out.ramSize = Get32(p + 16), out.freeRam = Get32(p + 20);
    const auto text = [&](size_t at, size_t size) {
        const std::string all(p + at, p + at + size);
        return all.substr(0, all.find('\0'));
    };
    out.name = text(26, name), out.manufacturer = text(26 + name, maker);
    return 0;
}

int DlpVfs::Write(uint32_t file, const uint8_t* data, size_t size) {
    int rc = Do(dlpVfsFileWrite, Out().U32(file).U32(uint32_t(size)).b);
    if (rc) return rc;
    // The bytes go as a message of their own, and the handheld answers a second time.
    if (!link.Send(Bytes(data, data + size))) return -1;
    Bytes reply;
    if (!link.Receive(reply, timeoutMs)) return -1;
    uint16_t error = 0;
    std::vector<DlpArg> args;
    if (!DlpParseResponse(reply, dlpVfsFileWrite, error, args)) return dlpGarbled;
    return error;
}

int DlpVfs::List(uint32_t folder, uint32_t& iterator, uint32_t bufferBytes, std::vector<VfsEntry>& out) {
    Bytes a;
    const int rc = Ask(dlpVfsDirEntryEnumerate, Out().U32(folder).U32(iterator).U32(bufferBytes).b, a, 8);
    if (rc) return rc;
    const uint32_t next = Get32(&a[0]), count = Get32(&a[4]);
    if (count > (a.size() - 8) / 5) return dlpGarbled;
    std::vector<VfsEntry> page;
    size_t at = 8;
    for (uint32_t i = 0; i < count; ++i) {
        VfsEntry e;
        if (a.size() < at + 5 || !Text(a, at + 4, e.name) || e.name.empty()) return dlpGarbled;
        e.attributes = Get32(&a[at]);
        // Sony's handhelds answer with them in the high half.
        if (!(e.attributes & 0xffff)) e.attributes >>= 16;
        at += 4 + ((e.name.size() + 2) & ~size_t(1));
        page.push_back(std::move(e));
    }
    iterator = next;
    out.insert(out.end(), std::make_move_iterator(page.begin()), std::make_move_iterator(page.end()));
    return 0;
}

}  // namespace frondSync
