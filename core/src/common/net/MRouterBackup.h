#pragma once

// The Sony Ericsson P800, P900 and P910i's backup service on TCP port 3003 of the PC link. A request is a 32-bit
// length, a command byte and its data. A reply is a 32-bit length, a status, the unpacked size and the data as a
// zlib stream. Text is a 16-bit count and UTF-16LE. The service only lists and reads files and closes the
// programs that use them, so files go back through the file service (MRouterFiles.h).

#include "MRouterFiles.h"
#include "zip/miniz.h"

namespace frondNet::mRouterFiles {

struct BackupEntry {
    std::string path;  // "C:\System\Data\x", a folder without a \ at the end
    uint32_t attributes{0};
    uint64_t modified{0};  // microseconds since 0 AD
    uint32_t size{0};
    bool folder{false};
};

class BackupClient {
   public:
    explicit BackupClient(Stream& stream) : stream(stream) {}

    // Closes the programs that keep files open, and starts them again.
    void CloseFiles() { Expect(closeAll, {0}, "Close programs"); }
    void ReopenFiles() { Expect(restartAll, {}, "Start programs"); }

    // Everything on a drive, each folder before what is in it.
    std::vector<BackupEntry> List(char drive) {
        Bytes request;
        AppendText(request, std::string(1, drive) + ":\\");
        Append16(request, longestPath);
        Append32(request, 0);  // changed since: everything
        Append32(request, 0);
        Append32(request, 1);  // with the folders below
        const auto reply = Expect(list, request, "List drive");
        Reader in{reply};
        auto root = in.Text();
        in.Take(4);
        const auto count = in.Word16();
        std::vector<BackupEntry> entries;
        AddFolder(in, root, count, entries, 0);
        Require(in.at == reply.size());
        return entries;
    }

    // Reads files into write, called once for each with the phone's error (0 when it was read) and its contents.
    void Read(const std::vector<BackupEntry>& files,
              const std::function<void(const BackupEntry&, int32_t, const Bytes&)>& write) {
        for (size_t i = 0; i < files.size();) {
            // Several small files fit one reply. A large one goes alone and is cut across replies.
            size_t end = i, bytes = 0;
            do bytes += size_t(files[end++].size) + fileHeader;
            while (end < files.size() && end - i < filesPerRequest && bytes + files[end].size + fileHeader <= replyBytes / 2);
            Bytes request;
            Append16(request, uint16_t(end - i));
            for (size_t j = i; j < end; ++j) AppendText(request, files[j].path);
            const auto reply = Expect(read, request, "Read files");
            Reader in{reply};
            for (; i < end; ++i) {
                const auto error = int32_t(int8_t(*in.Take(1)));
                Bytes data;
                if (!error) {
                    const auto room = replyBytes - in.at - 4;
                    auto count = in.Word32();
                    in.AppendTo(data, count);
                    // A file that filled its reply may have more.
                    for (bool more = count == room; more;) {
                        Require(i + 1 == end);
                        const auto next = Expect(read, {0, 0}, "Read file");
                        if (next.empty()) break;
                        Reader rest{next};
                        count = rest.Word32();
                        rest.AppendTo(data, count);
                        Require(rest.at == next.size() && data.size() <= largestFile);
                        more = count == replyBytes - 4;
                    }
                }
                write(files[i], error, data);
            }
            Require(in.at == reply.size());
        }
    }

   private:
    enum Command : uint8_t { closeAll = 0, restartAll = 2, list = 5, read = 6 };
    static constexpr uint16_t longestPath = 257;  // the service leaves out paths this long or longer
    static constexpr size_t replyBytes = 0x9fe6;  // unpacked, for files
    static constexpr size_t fileHeader = 5, filesPerRequest = 32;
    static constexpr size_t largestReply = 8u << 20, largestFile = 512u << 20;

    struct Reader {
        const Bytes& data;
        size_t at{0};
        const uint8_t* Take(size_t count) {
            Require(count <= data.size() - at);
            at += count;
            return data.data() + at - count;
        }
        uint16_t Word16() { return Read16(Take(2)); }
        uint32_t Word32() { return Read32(Take(4)); }
        std::string Text() {
            const size_t count = Word16();
            const auto* bytes = Take(2 * count);
            std::u16string wide;
            for (size_t i = 0; i < count; ++i) wide.push_back(Read16(bytes + 2 * i));
            auto text = frondStorage::fat::utf8(wide);
            Require(frondStorage::fat::utf16(text) == wide && text.find('\0') == std::string::npos);
            return text;
        }
        void AppendTo(Bytes& out, size_t count) {
            const auto* bytes = Take(count);
            out.insert(out.end(), bytes, bytes + count);
        }
    };

    static void AppendText(Bytes& out, const std::string& text) {
        const auto wide = frondStorage::fat::utf16(text);
        Append16(out, uint16_t(wide.size()));
        for (const auto unit : wide) Append16(out, unit);
    }

    static void AddFolder(Reader& in, const std::string& folder, unsigned count, std::vector<BackupEntry>& entries,
                          unsigned depth) {
        Require(depth < 64);
        for (unsigned i = 0; i < count; ++i) {
            BackupEntry entry;
            const auto name = in.Text();
            Require(!name.empty() && name != "." && name != ".." && name.find_first_of("/\\:\r\n") == std::string::npos);
            entry.path = folder + name;
            entry.attributes = in.Word32();
            entry.folder = entry.attributes & 0x10;
            Require(entries.size() < 100000);
            if (entry.folder) {
                const auto children = in.Word16();
                entries.push_back(entry);
                AddFolder(in, entry.path + '\\', children, entries, depth + 1);
                continue;
            }
            entry.modified = in.Word32();
            entry.modified |= uint64_t(in.Word32()) << 32;
            entry.size = in.Word32();
            in.Text();  // its type
            entries.push_back(entry);
        }
    }

    Bytes Expect(Command command, const Bytes& data, const char* action) {
        auto request = Word(uint32_t(data.size() + 1));
        request.push_back(command);
        request.insert(request.end(), data.begin(), data.end());
        stream.Send(request.data(), request.size());
        std::array<uint8_t, 12> header{};
        stream.Receive(header.data(), header.size());
        const auto length = Read32(header.data()), size = Read32(header.data() + 8);
        Require(length >= 8 && length <= largestReply + 8 && size <= largestReply);
        Bytes packed(length - 8), reply(size);
        if (!packed.empty()) stream.Receive(packed.data(), packed.size());
        const auto status = int32_t(Read32(header.data() + 4));
        if (status) throw GuestError(action, status);
        if (size) {
            mz_ulong got = size;
            Require(mz_uncompress(reply.data(), &got, packed.data(), mz_ulong(packed.size())) == MZ_OK && got == size);
        }
        return reply;
    }

    Stream& stream;
};

}  // namespace frondNet::mRouterFiles
