#include "DockServices.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <codecvt>
#include <locale>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <set>

#include "MnpLink.h"
#include "Nsof.h"
#include "storage/Io.h"
#include "sync/NewtonSync.h"

namespace frondNewton {
namespace {
constexpr size_t maxFileBytes = 32 * 1024 * 1024;
constexpr unsigned maxSoups = 1024;
constexpr unsigned maxEntries = 65536;
const std::array<uint8_t, 8> archiveMagic{'F', 'R', 'N', 'D', 'N', 'W', 'T', 1};

struct Store {
    std::string name, kind;
    Bytes descriptor;
    bool readOnly{};
};
struct Soup {
    Bytes name;
    Bytes info;
    std::vector<Bytes> records;
};
struct Backup {
    uint32_t model{};
    std::string name, kind;
    std::vector<Soup> soups;
};

uint16_t half(const uint8_t* data) { return uint16_t((uint16_t(data[0]) << 8) | data[1]); }

bool readFile(const std::filesystem::path& path, Bytes& data) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    if (size <= 0 || uint64_t(size) > maxFileBytes) return false;
    data.resize(size_t(size));
    file.seekg(0);
    return bool(file.read(reinterpret_cast<char*>(data.data()), size));
}

bool writeFile(const std::filesystem::path& path, const Bytes& bytes) {
    std::filesystem::path partial;
    if (!frondStorage::createTemp(frondStorage::folderOf(path), ".frond-newton-", partial)) return false;
    bool written = false;
    {
        frondStorage::Fd file(::open(partial.string().c_str(), O_WRONLY | O_CLOEXEC));
        written = file.fd >= 0 && frondStorage::writeAllAt(file.fd, bytes.data(), bytes.size(), 0) && fsync(file.fd) == 0;
    }
    if (!written) {
        frondStorage::removePath(partial);
        return false;
    }
    std::error_code error;
    std::filesystem::rename(partial, path, error);
    if (error) frondStorage::removePath(partial);
    return !error;

}

bool appendBlob(Bytes& out, const uint8_t* data, size_t size) {
    if (out.size() > maxFileBytes - 4 || size > maxFileBytes - out.size() - 4) return false;
    AppendWord(out, uint32_t(size));
    if (size) out.insert(out.end(), data, data + size);
    return true;
}
bool appendBlob(Bytes& out, const Bytes& bytes) { return appendBlob(out, bytes.data(), bytes.size()); }
bool appendBlob(Bytes& out, const std::string& value) {
    return appendBlob(out, reinterpret_cast<const uint8_t*>(value.data()), value.size());
}

class ArchiveReader {
   public:
    explicit ArchiveReader(const Bytes& bytes) : bytes(bytes), next(archiveMagic.size()) {}

    bool Word(uint32_t& value) {
        if (bytes.size() - next < 4) return false;
        value = ReadWord(bytes.data() + next);
        next += 4;
        return true;
    }

    template <typename T>
    bool Blob(T& value) {
        uint32_t size;
        if (!Word(size) || size > bytes.size() - next) return false;
        value.assign(bytes.begin() + next, bytes.begin() + next + size);
        next += size;
        return true;
    }

    bool End() const { return next == bytes.size(); }

   private:
    const Bytes& bytes;
    size_t next;
};

bool validName(const Bytes& name) {
    if (name.size() < 4 || name.size() > 256 || (name.size() & 1) || half(name.data() + name.size() - 2)) return false;
    for (size_t i = 0; i + 2 < name.size(); i += 2)
        if (!half(name.data() + i)) return false;
    return true;
}

bool readObject(const Bytes& body, Nsof& graph, Nsof::Id& root) {
    size_t offset = 0;
    return graph.Read(body, offset, root) && offset == body.size();
}

bool archive(const Backup& backup, Bytes& out) {
    out.assign(archiveMagic.begin(), archiveMagic.end());
    AppendWord(out, backup.model);
    if (!appendBlob(out, backup.name) || !appendBlob(out, backup.kind)) return false;
    AppendWord(out, uint32_t(backup.soups.size()));
    for (const auto& soup : backup.soups) {
        if (!appendBlob(out, soup.name) || !appendBlob(out, soup.info) || out.size() > maxFileBytes - 4) return false;
        AppendWord(out, uint32_t(soup.records.size()));
        for (const auto& record : soup.records)
            if (!appendBlob(out, record)) return false;
    }
    return true;
}

bool unarchive(const Bytes& bytes, Backup& out) {
    if (bytes.size() < archiveMagic.size() || !std::equal(archiveMagic.begin(), archiveMagic.end(), bytes.begin()))
        return false;
    ArchiveReader reader(bytes);
    uint32_t count, entries;
    if (!reader.Word(out.model) || !reader.Blob(out.name) || !reader.Blob(out.kind) ||
        out.name.empty() || out.kind.empty() || out.name.size() > 256 || out.kind.size() > 256 ||
        !reader.Word(count) || count > maxSoups) return false;
    std::set<Bytes> names;
    for (uint32_t i = 0; i < count; ++i) {
        Soup soup;
        if (!reader.Blob(soup.name) || !validName(soup.name) || !names.insert(soup.name).second ||
            !reader.Blob(soup.info) || !reader.Word(entries) || entries > maxEntries) return false;
        if (!soup.info.empty()) {
            Nsof graph;
            Nsof::Id root;
            if (!readObject(soup.info, graph, root)) return false;
        }
        for (uint32_t j = 0; j < entries; ++j) {
            Bytes record;
            Nsof graph;
            Nsof::Id root;
            if (!reader.Blob(record) || !readObject(record, graph, root) ||
                graph.Get(root)->kind != Nsof::Kind::frame) return false;
            soup.records.push_back(std::move(record));
        }
        out.soups.push_back(std::move(soup));
    }
    return reader.End();
}

bool request(DockProtocol& dock, uint32_t command, uint32_t reply, DockMessage& message, const Bytes& body = {}) {
    return dock.Send(command, body) && dock.Expect(reply, message);
}

bool command(DockProtocol& dock, uint32_t tag, const Bytes& body = {}) {
    return dock.Send(tag, body) && dock.Result();
}

bool stores(DockProtocol& dock, std::vector<Store>& out) {
    DockMessage message;
    if (!request(dock, Tag("gsto"), Tag("stor"), message)) return false;
    Nsof graph;
    Nsof::Id root;
    if (!readObject(message.body, graph, root)) return dock.Fail("Invalid list of Newton stores.");
    const auto& list = *graph.Get(root);
    if (list.kind != Nsof::Kind::array && list.kind != Nsof::Kind::plainArray) return dock.Fail("Invalid Newton store list.");
    for (const auto id : list.values) {
        Store store;
        store.name = graph.Text(graph.Slot(id, "name"));
        store.kind = graph.Text(graph.Slot(id, "kind"));
        const auto* readOnly = graph.Get(graph.Slot(id, "readOnly"));
        store.readOnly = readOnly && readOnly->kind != Nsof::Kind::nil;
        if (store.name.empty() || store.kind.empty() || !graph.Write(id, store.descriptor, graph.Version()))
            return dock.Fail("Invalid Newton store information.");
        out.push_back(std::move(store));
    }
    return true;
}

bool selectedStore(DockProtocol& dock, const Backup* backup, Store& out, bool setTime = true) {
    std::vector<Store> list;
    if (!stores(dock, list)) return false;
    const auto chosen = std::find_if(list.begin(), list.end(), [&](const Store& store) {
        return backup ? store.name == backup->name && store.kind == backup->kind : store.kind == "Internal";
    });
    if (chosen == list.end() || (backup && chosen->readOnly)) return dock.Fail("The Newton store is unavailable.");
    out = std::move(*chosen);
    DockMessage time;
    return command(dock, Tag("ssto"), out.descriptor) &&
           (!setTime || request(dock, Tag("stme"), Tag("time"), time, Word(0)));
}

bool soupNames(DockProtocol& dock, std::vector<Bytes>& names) {
    DockMessage message;
    if (!request(dock, Tag("gets"), Tag("soup"), message)) return false;
    Nsof graph;
    Nsof::Id root;
    size_t offset = 0;
    if (!graph.Read(message.body, offset, root)) return dock.Fail("Invalid list of Newton soups.");
    const auto& list = *graph.Get(root);
    if ((list.kind != Nsof::Kind::array && list.kind != Nsof::Kind::plainArray) || list.values.size() > maxSoups)
        return dock.Fail("Invalid Newton soup list.");
    for (auto id : list.values) {
        const auto* name = graph.Get(id);
        if (!name || name->kind != Nsof::Kind::string || !validName(name->bytes)) return dock.Fail("Invalid Newton soup name.");
        names.push_back(name->bytes);
    }
    return true;
}

bool readSoup(DockProtocol& dock, Soup& soup, size_t& remaining, bool metadata) {
    DockMessage message;
    if (!command(dock, Tag("ssou"), soup.name)) return false;
    if (metadata) {
        if (!request(dock, Tag("gsin"), Tag("sinf"), message)) return false;
        if (message.body.size() > remaining) return dock.Fail("The backup exceeds its size limit.");
        remaining -= message.body.size();
        soup.info = std::move(message.body);
    }
    if (!request(dock, Tag("gids"), Tag("sids"), message)) return false;
    const auto& ids = message.body;
    if (ids.size() < 4 || (ids.size() & 3) || ReadWord(ids.data()) != ids.size() / 4 - 1 || ids.size() / 4 - 1 > maxEntries)
        return dock.Fail("Invalid Newton record list.");
    for (size_t i = 4; i < ids.size(); i += 4) {
        DockMessage record;
        if (!request(dock, Tag("rete"), Tag("entr"), record, Word(ReadWord(ids.data() + i)))) return false;
        if (record.body.empty() || record.body.size() > remaining) return dock.Fail("The backup exceeds its size limit.");
        remaining -= record.body.size();
        soup.records.push_back(std::move(record.body));
    }
    return true;
}

uint32_t model(const DockProtocol& dock) {
    const auto& info = dock.NewtonInfo();
    return info.size() >= 16 ? ReadWord(info.data() + 12) : 0;
}

bool restore(DockProtocol& dock, const Backup& backup, const DockProgress& progress) {
    if (!model(dock) || model(dock) != backup.model) return dock.Fail("This backup is for a different Newton model.");
    Store store;
    std::vector<Bytes> names;
    if (!selectedStore(dock, &backup, store) || !soupNames(dock, names)) return false;
    for (const auto& soup : backup.soups)
        if (std::find(names.begin(), names.end(), soup.name) == names.end())
            return dock.Fail("The Newton is missing the " + Utf16(soup.name) + " soup.");

    unsigned soups = 0;
    for (const auto& soup : backup.soups) {
        if (!command(dock, Tag("ssou"), soup.name) || !command(dock, Tag("esou"))) return false;
        if (progress) progress(++soups, unsigned(backup.soups.size()) + 1);
        if (!soup.info.empty() && !command(dock, Tag("sinf"), soup.info)) return false;
        for (const auto& record : soup.records) {
            if (dock.Dante()) {
                if (!command(dock, Tag("auni"), record)) return false;
            } else {
                DockMessage reply;
                if (!request(dock, Tag("adde"), Tag("adid"), reply, record) || reply.body.size() != 4)
                    return dock.Fail("The Newton could not restore a record.");
            }
        }
    }
    if (progress) progress(soups + 1, soups + 1);
    return true;
}

bool packageName(const Bytes& data, std::string& name) {
    if (data.size() < 52 || (std::string_view(reinterpret_cast<const char*>(data.data()), 8) != "package0" &&
                             std::string_view(reinterpret_cast<const char*>(data.data()), 8) != "package1"))
        return false;
    const auto size = ReadWord(data.data() + 28);
    const auto directory = ReadWord(data.data() + 44);
    const auto parts = ReadWord(data.data() + 48);
    if (size != data.size() || directory < 52 || directory > size || parts > (directory - 52) / 32) return false;
    const auto start = 52 + parts * 32;
    const auto offset = half(data.data() + 24);
    const auto length = half(data.data() + 26);
    if ((length & 1) || offset > directory - start || length > directory - start - offset) return false;
    name = Utf16(data.data() + start + offset, length);
    return !name.empty();
}

bool removePackage(DockProtocol& dock, const std::string& name) {
    if (!dock.Dante()) return dock.Fail("On this Newton, remove packages in Preferences under Memory.");
    if (name.empty() || name.size() > 1024 || name.find('\0') != std::string::npos)
        return dock.Fail("Choose an installed Newton package.");
    Nsof graph;
    Nsof::Node node;
    node.kind = Nsof::Kind::string;
    try {
        std::wstring_convert<std::codecvt_utf8_utf16<char16_t>, char16_t> utf;
        for (const auto c : utf.from_bytes(name)) node.bytes.insert(node.bytes.end(), {uint8_t(c >> 8), uint8_t(c)});
    } catch (const std::range_error&) {
        return dock.Fail("Invalid Newton package name.");
    }
    node.bytes.insert(node.bytes.end(), {0, 0});
    Bytes encoded;
    if (!graph.Write(graph.Add(std::move(node)), encoded, 2)) return dock.Fail("Invalid Newton package name.");
    Store store;
    return selectedStore(dock, nullptr, store) && command(dock, Tag("rmvp"), encoded);
}

bool listPackages(DockProtocol& dock, std::string& result) {
    Store store;
    DockMessage message;
    if (!selectedStore(dock, nullptr, store) || !request(dock, Tag("gpid"), Tag("pids"), message)) return false;
    if (message.body.size() < 4) return dock.Fail("Invalid package list.");
    const auto count = ReadWord(message.body.data());
    size_t next = 4;
    for (uint32_t i = 0; i < count; ++i) {
        if (message.body.size() - next < 40) return dock.Fail("Truncated package list.");
        const auto length = ReadWord(message.body.data() + next + 36);
        next += 40;
        if (length > message.body.size() - next || (length & 1)) return dock.Fail("Invalid package name.");
        auto name = Utf16(message.body.data() + next, length);
        for (auto& c : name) if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        result += name + "\n";
        next += length;
    }
    return next == message.body.size() || dock.Fail("Invalid package list size.");
}

std::string escapedText(std::string_view text) {
    std::string out;
    for (char c : text) {
        if (c == '\n' || c == '\r') out += "\\n";
        else if (c == '\\' || c == ',' || c == ';') { out += '\\'; out += c; }
        else out += c;
    }
    return out;
}

std::string formatDate(int64_t minutes) {
    constexpr int64_t unixEpoch = 2082844800;
    const std::time_t when = int64_t(minutes) * 60 - unixEpoch;
    std::tm broken{};
#ifdef _WIN32
    if (gmtime_s(&broken, &when) != 0) return {};
#else
    if (!gmtime_r(&when, &broken)) return {};
#endif
    char text[32]{};
    return std::strftime(text, sizeof(text), "%Y%m%dT%H%M%S", &broken) ? text : std::string{};
}

bool noteText(const Nsof& graph, Nsof::Id root, std::string& out, size_t& visits, unsigned depth = 0) {
    if (depth > 4) return true;
    if (!visits) return false;
    --visits;
    if (const auto text = graph.Text(root); !text.empty()) {
        if (out.size() >= maxFileBytes || text.size() >= maxFileBytes - out.size()) return false;
        out += text + "\n";
        return true;
    }
    const auto* node = graph.Get(root);
    if (!node) return true;
    if (node->kind == Nsof::Kind::frame) {
        return noteText(graph, graph.Slot(root, "text"), out, visits, depth + 1) &&
               noteText(graph, graph.Slot(root, "data"), out, visits, depth + 1);
    }
    if (node->kind == Nsof::Kind::array || node->kind == Nsof::Kind::plainArray) {
        for (const auto id : node->values)
            if (!noteText(graph, id, out, visits, depth + 1)) return false;
    }
    return true;
}

bool exportRecords(DockProtocol& dock, DockAction action, const Backup& backup, Bytes& out) {
    std::string rendered;
    if (action == DockAction::dates) rendered = "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Frond//Newton//EN\r\n";
    uint32_t event = 0;
    for (const auto& soup : backup.soups) {
        for (const auto& record : soup.records) {
            Nsof graph;
            Nsof::Id root;
            if (!readObject(record, graph, root)) return dock.Fail("A Newton record could not be read for export.");
            const auto text = [&](Nsof::Id frame, std::string_view field) { return graph.Text(graph.Slot(frame, field)); };
            if (action == DockAction::notes) {
                size_t visits = maxEntries;
                if (!noteText(graph, root, rendered, visits)) return dock.Fail("The note is too large to export.");
            } else if (action == DockAction::names) {
                const auto person = graph.Slot(root, "name");
                const auto first = text(person, "first"), last = text(person, "last");
                auto name = text(root, "company");
                if (!first.empty() || !last.empty()) name = first + (first.empty() || last.empty() ? "" : " ") + last;
                if (name.empty()) name = graph.Text(person);
                if (name.empty()) continue;
                rendered += "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:" + escapedText(name) +
                            "\r\nN:" + escapedText(last) + ";" + escapedText(first) + ";;;\r\n";
                if (const auto company = text(root, "company"); !company.empty())
                    rendered += "ORG:" + escapedText(company) + "\r\n";
                if (const auto* phones = graph.Get(graph.Slot(root, "phones")); phones) {
                    for (const auto id : phones->values) {
                        const auto* phone = graph.Get(id);
                        if (!phone) continue;
                        const auto number = phone->kind == Nsof::Kind::binary ? Utf16(phone->bytes) : graph.Text(id);
                        if (!number.empty()) rendered += "TEL:" + escapedText(number) + "\r\n";
                    }
                }
                const auto address = text(root, "address"), city = text(root, "city");
                const auto region = text(root, "region"), postal = text(root, "postal_code"), country = text(root, "country");
                if (!address.empty() || !city.empty() || !region.empty() || !postal.empty() || !country.empty())
                    rendered += "ADR:;;" + escapedText(address) + ";" + escapedText(city) + ";" +
                                escapedText(region) + ";" + escapedText(postal) + ";" + escapedText(country) + "\r\n";
                rendered += "END:VCARD\r\n";
            } else {
                const auto start = graph.Integer(graph.Slot(root, "mtgStartDate"));
                if (!start) continue;
                const auto date = formatDate(*start);
                if (date.empty()) continue;
                auto title = text(root, "mtgText");
                if (title.empty()) title = text(root, "text");
                rendered += "BEGIN:VEVENT\r\nUID:" + std::to_string(++event) + "@frond-newton\r\nDTSTAMP:" +
                            date + "Z\r\nDTSTART:" + date + "\r\n";
                const auto duration = graph.Integer(graph.Slot(root, "mtgDuration"));
                if (duration && *duration > 0) rendered += "DTEND:" + formatDate(int64_t(*start) + *duration) + "\r\n";
                rendered += "SUMMARY:" + escapedText(title) + "\r\nEND:VEVENT\r\n";
            }
            if (rendered.size() > maxFileBytes) return dock.Fail("The export exceeds its size limit.");
        }
    }
    if (action == DockAction::dates) rendered += "END:VCALENDAR\r\n";
    out.assign(rendered.begin(), rendered.end());
    return true;
}

bool readSelected(DockProtocol& dock, DockAction action, Backup& backup, const DockProgress& progress) {
    Store store;
    std::vector<Bytes> names;
    if (!selectedStore(dock, nullptr, store) || !soupNames(dock, names)) return false;
    backup.model = model(dock);
    backup.name = std::move(store.name);
    backup.kind = std::move(store.kind);
    size_t remaining = maxFileBytes;
    for (auto& name : names) {
        const auto displayName = Utf16(name);
        const bool selected = action == DockAction::backup ||
                              (action == DockAction::notes && displayName == "Notes") ||
                              (action == DockAction::names && displayName == "Names") ||
                              (action == DockAction::dates && (displayName == "Calendar" || displayName == "Dates"));
        if (!selected) continue;
        Soup soup;
        soup.name = std::move(name);
        if (!readSoup(dock, soup, remaining, action == DockAction::backup)) return false;
        backup.soups.push_back(std::move(soup));
        if (progress && action == DockAction::backup) progress(unsigned(backup.soups.size()), unsigned(names.size()));
    }
    return !backup.soups.empty() || dock.Fail("The Newton did not report the requested soups.");
}
}  // namespace

bool SelectSyncStore(DockProtocol& dock, std::vector<Bytes>& soups, uint32_t& signature) {
    Store store;
    if (!selectedStore(dock, nullptr, store, false) || store.readOnly)
        return dock.Fail("The Newton Internal store is unavailable or read-only.");
    Nsof graph;
    Nsof::Id root;
    if (!readObject(store.descriptor, graph, root)) return dock.Fail("Invalid Newton store descriptor.");
    signature = uint32_t(graph.Integer(graph.Slot(root, "signature")).value_or(0));
    return soupNames(dock, soups);
}

bool ChangesNewton(DockAction action) {
    return action == DockAction::sync || action == DockAction::install || action == DockAction::remove || action == DockAction::restore;
}

DockJobResult RunDockJob(frondSync::SyncStream& wire, const DockJob& job, const DockProgress& progress) {
    Bytes input, output;
    Backup backup;
    std::string result;
    if (job.action == DockAction::install) {
        if (!readFile(job.path, input) || !packageName(input, result)) return {false, "Choose a valid Newton package."};
    } else if (job.action == DockAction::restore) {
        if (!readFile(job.path, input) || !unarchive(input, backup)) return {false, "Choose a valid Newton backup."};
    }

    MnpLink link(wire);
    if (!link.Accept(60'000)) return {false, link.Error()};
    DockProtocol dock(link);
    using Mode = DockProtocol::Mode;
    const auto mode = job.action == DockAction::install ? Mode::package :
                      job.action == DockAction::restore ? Mode::restore : Mode::synchronise;
    bool ok = dock.Open(mode);
    std::optional<frondSync::NewtonSync> sync;
    if (ok && dock.Dante()) {
        ok = dock.Send(Tag("dsnc"));
        if (ok && job.action != DockAction::applications && job.action != DockAction::remove) {
            const auto request = job.action == DockAction::install ? Tag("rins") :
                                 job.action == DockAction::restore ? Tag("rrst") : Tag("ssyn");
            ok = command(dock, request);
        }
    }
    if (ok) {
        switch (job.action) {
            case DockAction::sync:
                sync.emplace();
                ok = sync->Run(dock, progress, result);
                break;
            case DockAction::install:
                ok = command(dock, Tag("lpkg"), input);
                break;
            case DockAction::remove:
                ok = removePackage(dock, job.package);
                break;
            case DockAction::applications:
                ok = listPackages(dock, result);
                break;
            case DockAction::restore:
                ok = restore(dock, backup, progress);
                break;
            case DockAction::backup:
                ok = readSelected(dock, job.action, backup, progress) && archive(backup, output);
                break;
            case DockAction::notes:
            case DockAction::names:
            case DockAction::dates:
                ok = readSelected(dock, job.action, backup, progress) && exportRecords(dock, job.action, backup, output);
                break;
        }
    }
    if (ok && !dock.Close()) {
        ok = false;
        if (sync) result = dock.Error();
    }
    link.Disconnect();
    if (sync) ok = sync->Settle(ok, dock, result);
    if (!ok) return {false, sync && !result.empty() ? result : !dock.Error().empty() ? dock.Error() : !link.Error().empty() ? link.Error() :
                                                                     "The Newton Dock operation failed."};
    if (!ChangesNewton(job.action) && job.action != DockAction::applications && !writeFile(job.path, output)) return {false, "Could not write the Newton export."};
    return {true, std::move(result)};
}

}  // namespace frondNewton
