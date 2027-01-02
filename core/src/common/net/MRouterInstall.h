#pragma once

// The Sony Ericsson P800, P900 and P910i's software install service, INSTSRV, loaded through GENCSERV on TCP port
// 3000 of the PC link. The phone's own installer does the work and applies its own rules, and the service passes
// its questions to the PC to show. A call is type 3, a function, a part number, the parts, a status byte, a word
// and the data. Installer messages start with a 16-bit number, and text in them is UTF-16LE ending in 0.

#include <optional>

#include "MRouterFiles.h"

namespace frondNet::mRouterFiles {

struct InstallQuestion {
    enum class Kind { notice, confirm, choose, options };
    Kind kind{Kind::notice};
    std::string text;
    std::vector<std::string> items;  // to choose one of, or to turn on and off
    std::vector<bool> on;            // options: how they start
    uint16_t message{0};             // the phone's number for it
};
struct InstallAnswer {
    bool yes{false};
    unsigned choice{0};
    std::vector<bool> on;
};

// The phone's installer ended without installing it.
struct InstallStopped : std::runtime_error {
    InstallStopped(const std::string& why, bool refused, bool began) : std::runtime_error(why), refused(refused), began(began) {}
    const bool refused;  // one of its questions was answered no
    const bool began;    // it had begun to install, so some of it may be on the phone
};

class InstallClient {
   public:
    using Ask = std::function<InstallAnswer(const InstallQuestion&)>;
    using Progress = std::function<void(size_t, size_t)>;

    explicit InstallClient(Stream& stream) : stream(stream) {
        Bytes request(40);
        const std::string service = "GENCSERV";
        std::copy(service.begin(), service.end(), request.begin() + 4);
        request[36] = 6;
        stream.Send(request.data(), request.size());
        std::array<uint8_t, 4> status{};
        stream.Receive(status.data(), status.size());
        if (const auto code = int32_t(Read32(status.data()))) throw GuestError("Open install service", code);
        Bytes load{1, 7};
        for (const char c : std::string("INSTSRV")) Append16(load, uint8_t(c));
        const auto reply = Exchange(load);
        Require(reply.size() >= 1);
        if (reply[0]) throw GuestError("Start the installer", int8_t(reply[0]));
        Bytes versions;
        Append16(versions, 1);
        Append16(versions, 2);
        const auto hello = Call(init, versions);
        Require(hello.size() >= 8 && Read16(hello.data()) == 0);
    }

    // Installs a .sis and gives its name. False from ask to a question the installer needs a yes to stops it, and it
    // then throws. name is the file's own, without folders.
    std::string Install(const std::string& name, const Bytes& sis, const Ask& ask, const Progress& progress) {
        Require(!sis.empty() && sis.size() < 64u << 20);
        auto request = Word(uint32_t(sis.size()));
        const auto wide = frondStorage::fat::utf16(name);
        for (const auto unit : wide) Append16(request, unit);
        Append16(request, 0);
        std::string product, version, why;
        bool refused = false, began = false;
        uint64_t given = 0;
        unsigned calls = 0;
        for (auto reply = Call(start, request);;) {
            // Ends an installer that never does. It may read the file more than once.
            Require(++calls < 100000 + sis.size() / 64);
            Reader in{reply};
            const auto message = in.Word16();
            Bytes answer;
            auto function = respond;
            const auto put = [&](const InstallQuestion& question) {
                auto shown = question;
                shown.message = message;
                const auto result = ask(shown);
                if (question.kind != InstallQuestion::Kind::notice && !result.yes) refused = true;
                return result;
            };
            const auto yesNo = [&](const std::string& text) {
                Append16(answer, put({InstallQuestion::Kind::confirm, text, {}, {}, 0}).yes);
            };
            switch (message) {
                case 1: {  // wants a part of the file
                    const auto offset = in.Word32(), count = in.Word32();
                    Require(count && offset <= sis.size() && count <= sis.size() - offset);
                    Require((given += count) <= 16 * uint64_t(sis.size()) + (1u << 20));
                    progress(offset, sis.size());
                    answer.assign(sis.begin() + std::ptrdiff_t(offset), sis.begin() + std::ptrdiff_t(offset + count));
                    function = data;
                    break;
                }
                case 2: {  // about to install
                    product = in.Text();
                    in.Word16();
                    const auto major = in.Word16(), minor = in.Word16();
                    in.Word32();
                    const auto flags = in.Word16();
                    version = std::to_string(major) + "." + (minor < 10 ? "0" : "") + std::to_string(minor);
                    std::string signer;
                    if (flags & 1) {
                        in.Take(12);
                        signer = Certificate(in);
                        in.Text();
                        in.Text();
                    }
                    const auto vendor = in.Text();
                    auto text = "Install " + product + " " + version + "?";
                    if (!signer.empty()) text += "\nSigned by " + signer + ".";
                    else if (!vendor.empty()) text += "\nSupplier: " + vendor;
                    yesNo(text);
                    break;
                }
                case 3: {  // the language
                    InstallQuestion question{InstallQuestion::Kind::choose, "Choose a language for " + in.Text() + ".", {}, {}, 0};
                    while (const auto code = in.Word16()) question.items.push_back(Language(code));
                    const auto result = question.items.size() == 1 ? InstallAnswer{true, 0, {}} : put(question);
                    Require(!result.yes || result.choice < question.items.size());
                    Append16(answer, result.yes ? result.choice : 0xffff);
                    break;
                }
                case 4: {  // the drive, with sizes in KB
                    const auto what = in.Text();
                    const auto size = in.Word32();
                    InstallQuestion question{InstallQuestion::Kind::choose,
                                             "Choose where to install " + what + (size ? " (" + Kilobytes(size) + ")." : "."), {}, {}, 0};
                    std::vector<uint8_t> letters;
                    while (const auto drive = in.Word16()) {
                        const auto volume = in.Text();
                        const auto room = in.Word32();
                        letters.push_back(uint8_t(drive));
                        question.items.push_back(std::string(1, char(drive)) + ":" + (volume.empty() ? "" : " " + volume) + ", " +
                                                 Kilobytes(room) + " free");
                    }
                    const auto result = put(question);
                    Require(!result.yes || result.choice < letters.size());
                    answer.push_back(result.yes ? letters[result.choice] : 0);
                    break;
                }
                case 5: {
                    const auto kind = in.Word16();
                    const auto text = in.Text();
                    yesNo(Query(kind, text, version));
                    break;
                }
                case 6: {  // the package's own text
                    const auto text = in.Text();
                    const auto buttons = in.Word16();
                    if (buttons) yesNo(text);
                    else {
                        put({InstallQuestion::Kind::notice, text, {}, {}, 0});
                        Append16(answer, 1);
                    }
                    break;
                }
                case 7: {
                    InstallQuestion question{InstallQuestion::Kind::options, "Choose what to install with " + in.Text() + ".", {}, {}, 0};
                    const auto count = in.Word32();
                    Require(count < 1000);
                    for (uint32_t i = 0; i < count; ++i) {
                        question.items.push_back(in.Text());
                        question.on.push_back(in.Word16() != 0);
                    }
                    const auto result = put(question);
                    Append16(answer, result.yes);
                    for (uint32_t i = 0; i < count; ++i) answer.push_back(i < result.on.size() && result.on[i]);
                    break;
                }
                case 8: {  // why it stopped, shown with the result
                    const auto code = in.Word16();
                    why = Notice(code, in.Text());
                    break;
                }
                case 9:
                case 0x13:
                    yesNo(in.Text());
                    break;
                case 0xa: {
                    auto text = in.Text();
                    const auto count = in.Word32();
                    Require(count < 1000);
                    for (uint32_t i = 0; i < count; ++i) text += "\n" + in.Text();
                    yesNo(text);
                    break;
                }
                case 0xb: {
                    const auto text = in.Text();
                    const auto problem = in.Word16();
                    yesNo("The phone can't check who made " + (text.empty() ? std::string("this") : text) +
                          (problem == unsignedFile ? "" : " (problem " + std::to_string(problem) + ")") + ". Install it anyway?");
                    break;
                }
                case 0xf: {  // progress and the result
                    const auto code = in.Word16();
                    const auto value = in.Word32();
                    if (code == error && why.empty()) why = Problem(int32_t(value));
                    if (code == failed || code == done || code == cancelled) return Result(product, code == done, refused, began, why);
                    // A stage of the work. With an app to replace, more questions can come after it.
                    if (code != error) began = true;
                    break;
                }
                case 0x10:
                    return Result(product, false, true, began, why);
                case 0x11:
                case 0x12:
                    break;
                default:
                    // Nothing Frond can show, so the installer hears no.
                    refused = true;
                    why = "The program needs an answer Frond can't give (" + std::to_string(message) + ").";
                    answer.assign(6, 0);
                    break;
            }
            reply = Call(function, answer);
        }
    }

   private:
    // 2 to 14 all pass an answer on. The P900 and P910i take 17 too, but the P800's installer stops at it.
    enum Function : uint8_t { init = 0, start = 1, respond = 2, data = 0xf };
    // What a message 15 says, besides the stages of the install.
    static constexpr uint16_t failed = 6, done = 7, cancelled = 0xb, error = 0xc;
    static constexpr uint16_t unsignedFile = 1;  // message 11's reason
    static constexpr size_t largestReply = 1u << 20;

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
            std::u16string wide;
            // Symbian's own line and paragraph marks.
            while (const auto unit = Word16()) wide.push_back(unit == 0x2028 || unit == 0x2029 ? u'\n' : char16_t(unit));
            return frondStorage::fat::utf8(wide);
        }
    };

    static std::string Certificate(Reader& in) {
        if (!in.Word16()) return {};
        const auto subject = in.Text();
        in.Text();
        in.Take(24);
        in.Text();
        in.Take(4);
        return subject;
    }

    static std::string Kilobytes(uint32_t size) {
        return size < 1024 ? std::to_string(size) + " KB" : std::to_string(size / 1024) + "." + std::to_string(size % 1024 * 10 / 1024) + " MB";
    }

    static std::string Language(unsigned code) {
        static constexpr const char* names[] = {
            "", "English", "French", "German", "Spanish", "Italian", "Swedish", "Danish", "Norwegian", "Finnish", "American English",
            "Swiss French", "Swiss German", "Portuguese", "Turkish", "Icelandic", "Russian", "Hungarian", "Dutch", "Belgian Flemish",
            "Australian English", "Belgian French", "Austrian German", "New Zealand English", "International French", "Czech", "Slovak",
            "Polish", "Slovenian", "Taiwan Chinese", "Hong Kong Chinese", "PRC Chinese", "Japanese", "Thai"};
        return code < std::size(names) ? names[code] : "Language " + std::to_string(code);
    }

    static std::string Query(unsigned kind, const std::string& text, const std::string& version) {
        if (kind == 0) return text + " is already installed. Replace it with version " + version + "?";
        if (kind == 4) return text + " may not be made for this phone. Install it anyway?";
        return (text.empty() ? "The installer asks to go on" : text) + " (question " + std::to_string(kind) + ").";
    }
    static std::string Notice(unsigned code, const std::string& text) {
        if (code == 11) return "The phone's installer says this isn't a Symbian installer.";
        return (text.empty() ? "The installer stopped" : text) + " (message " + std::to_string(code) + ").";
    }
    static std::string Problem(int32_t code) {
        if (code == -20) return "The file is damaged.";
        if (code == -26) return "There isn't enough room on the phone.";
        if (code == -4) return "The phone is out of memory.";
        return "The phone's installer couldn't install this file (error " + std::to_string(code) + ").";
    }

    static std::string Result(const std::string& product, bool ok, bool refused, bool began, const std::string& why) {
        if (ok) return product;
        if (!why.empty()) throw InstallStopped(why, refused, began);
        throw InstallStopped(refused ? "The install was stopped." : "The phone's installer stopped.", refused, began);
    }

    Bytes Exchange(const Bytes& request) {
        const auto length = Word(uint32_t(request.size()));
        Bytes message(length);
        message.insert(message.end(), request.begin(), request.end());
        stream.Send(message.data(), message.size());
        std::array<uint8_t, 4> size{};
        stream.Receive(size.data(), size.size());
        const auto count = Read32(size.data());
        Require(count && count <= 65534);
        Bytes reply(count);
        stream.Receive(reply.data(), reply.size());
        return reply;
    }

    Bytes Call(Function function, const Bytes& data) {
        Bytes out;
        for (uint32_t part = 1, parts = 1; part <= parts; ++part) {
            Bytes request{3, function};
            Append16(request, uint16_t(part));
            Append16(request, uint16_t(parts));
            request.push_back(0);
            Append32(request, 0);
            if (part == 1) request.insert(request.end(), data.begin(), data.end());
            const auto reply = Exchange(request);
            Require(reply.size() >= 11 && reply[0] == 3 && Read16(reply.data() + 2) == part);
            if (reply[6]) throw GuestError("Install", int8_t(reply[6]));
            parts = Read16(reply.data() + 4);
            Require(reply.size() - 11 <= largestReply - out.size());
            out.insert(out.end(), reply.begin() + 11, reply.end());
        }
        Require(!out.empty());
        return out;
    }

    Stream& stream;
};

}  // namespace frondNet::mRouterFiles
