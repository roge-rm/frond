#pragma once

#include "HostUartPort.h"
#include "SerialHostRoute.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace frond::nokiaGeos {

// Passive PCCom on a virtual DOS drive. The guest never sees host paths.
class PcComHost {
public:
    static constexpr size_t maxFiles = 128;
    enum class Mode { files, backup, contacts };
    explicit PcComHost(bool writable = false) : PcComHost(writable ? Mode::backup : Mode::files) {}
    explicit PcComHost(Mode mode) : writable(mode == Mode::backup), contactExport(mode == Mode::contacts) {
        if (writable) directories.emplace(backup);
    }
    PcComHost(const PcComHost&) = delete;
    PcComHost& operator=(const PcComHost&) = delete;

    bool stage(std::string name, std::vector<uint8_t> bytes) {
        name = upper(name);
        if (!dosName(name) || files.size() == maxFiles || files.count(std::string(staging) + "\\" + name) ||
            bytes.size() > capacity - used) return false;
        used += bytes.size();
        files.emplace(std::string(staging) + "\\" + name, std::move(bytes));
        return true;
    }

    bool stageRestoreEntry(std::string_view entry, bool directory, std::vector<uint8_t> bytes) {
        if (writable || backupCompleted || entry.empty() || entry.size() > 117 ||
            entry.find('\\') != entry.npos || entry.front() == '/') return false;
        auto relative = upper(entry);
        if (directory && relative.back() == '\\') relative.pop_back();
        const auto sought = std::string(staging) + '\\' + relative;
        const auto path = pathFrom(sought);
        if (path != sought || (directory ? path != backup && !inBackup(path) : !inBackup(path)) ||
            !archiveEntries.insert(path).second || files.count(path)) return false;
        if (!directory && (directories.count(path) || files.size() == maxFiles ||
                           bytes.size() > remainingBytes())) return false;

        for (auto dir = directory ? path : parentDirectory(path); !directories.count(dir);
             dir = parentDirectory(dir)) {
            if (files.count(dir) || directories.size() == maxFiles) return false;
            directories.insert(dir);
        }
        if (!directory) {
            used += bytes.size();
            files.emplace(path, std::move(bytes));
        }
        return true;
    }

    size_t remainingBytes() const { return capacity - used; }
    const auto& sharedFiles() const { return files; }
    const auto& sharedDirectories() const { return directories; }
    bool pcSuiteOpen() const { return suiteOpen; }
    bool suiteReady() const { return suiteOpen && !ack && input == Input::idle; }
    bool exportReady() const { return suiteReady() && suiteExported; }
    unsigned expectedContacts() const { return contactCount; }
    bool backupComplete() const { return backupCompleted; }
    bool backupReplyDrained() const { return backupCompleted && output.empty(); }
    bool contactsDrained() const { return !contactsPath.empty() && !uploadFailed && output.empty(); }
    bool contactsFailed() const { return contactExport && uploadFailed; }
    const std::string& exportedContactsPath() const { return contactsPath; }
    bool restoreCanSave() const { return archiveEntries.empty() || (restoreCompleted && !restoreFailed); }
    bool restoreReplyDrained() const { return restoreCompleted && !restoreFailed && restoreAckOff && output.empty(); }
    bool restoreTransferFailed() const { return restoreFailed; }
    void readOnly() { writable = false; backupStarted = false; }
    void setRobustDownloads(bool enabled) { robustDownloads = enabled; }

    // Startup commands may span several robust frames. EBoff hands control to the PC.
    std::string startupReply(std::string_view payload, bool& finalReply, size_t* uploadAt = nullptr) {
        if (uploadAt) *uploadAt = payload.npos;
        if (payload == "\x1b" "RK") return {};
        for (size_t i = 0; i < payload.size(); ++i) {
            const uint8_t byte = payload[i];
            // In robust mode the name and length can follow XF in the same frame.
            if (uploadAt && input == Input::transferType && byte == 1) {
                input = Input::idle;
                *uploadAt = i + 1;
                break;
            }
            if (!finalReply && input == Input::argument && command == tag('E', 'B') &&
                argument == "off" && byte == '!') {
                input = Input::idle;
                argument.clear();
                echo = false;
                send("Echoback = off;\r\n");
                finalReply = true;
            } else write(byte);
        }
        std::string response;
        while (!output.empty()) response += char(read());
        return response;
    }

    SerialHostHooks hooks() {
        return {
            this,
            [](void* context) { return static_cast<PcComHost*>(context)->read(); },
            [](uint_fast16_t byte, void* context) {
                static_cast<PcComHost*>(context)->write(uint8_t(byte));
            },
            [](void* context) { return static_cast<PcComHost*>(context)->pending(); },
            [](void* context) { static_cast<PcComHost*>(context)->reset(); },
            nullptr,
        };
    }

private:
    static constexpr size_t capacity = 16 * 1024 * 1024;
    static constexpr uint8_t esc = 0x1b, sync = 0xff;
    static constexpr size_t blockSize = 1024;
    static constexpr std::string_view root = "C:\\";
    static constexpr std::string_view staging = "C:\\NSERVER";
    static constexpr std::string_view backup = "C:\\NSERVER\\BACKUP";
    static constexpr std::string_view backupChild = "C:\\NSERVER\\BACKUP\\";
    enum class Input {
        idle, first, second, argument, transferType, transferPath, fileSync, blockAck, fileAck,
        receiveSize, receiveStart, receiveData, receiveQuoted, receiveCrcLow, receiveCrcHigh,
        receiveEndLow, receiveEndHigh
    };

    bool suiteOpen = false, suiteExported = false;
    unsigned contactCount = 0;
    bool writable;
    const bool contactExport;
    std::string contactsPath;
    std::vector<std::string> contactFragments;
    std::map<std::string, std::vector<uint8_t>> files;
    std::set<std::string> archiveEntries;
    std::set<std::string> directories{std::string(root), std::string(staging)};
    std::string current{staging};
    bool backupStarted = false, backupCompleted = false, uploadFailed = false;
    bool restoreStarted = false, restoreCompleted = false;
    bool restoreAckOff = false, restoreFailed = false;
    std::deque<uint8_t> output;
    std::string argument;
    uint16_t command = 0;
    Input input = Input::idle;
    bool echo = false, ack = false, robustDownloads = false;
    uint8_t transferType = 0;
    size_t used = 0, offset = 0;
    unsigned retries = 0;
    const std::vector<uint8_t>* sending = nullptr;
    std::string receivePath;
    std::vector<uint8_t> received;
    std::array<uint8_t, blockSize> receiveBlock{};
    size_t receiveCount = 0;
    bool nameBlock = false, firstBlock = false;
    uint32_t receiveSize = 0;
    unsigned lengthBytes = 0;
    uint16_t receiveChecksum = 0;

    static constexpr uint16_t tag(char first, char second) {
        return (uint16_t(first) << 8) | uint8_t(second);
    }

    static std::string upper(std::string_view text) {
        std::string result(text);
        for (auto& c : result) {
            if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
            if (c == '/') c = '\\';
        }
        return result;
    }

    static bool dosName(std::string_view name) {
        const auto dot = name.find('.');
        const auto base = name.substr(0, dot);
        const auto extension = dot == name.npos ? std::string_view() : name.substr(dot + 1);
        const auto allowed = [](char c) {
            return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '@' || c == '~';
        };
        return !base.empty() && base.size() <= 8 && extension.size() <= 3 &&
               (dot == name.npos || !extension.empty()) &&
               std::all_of(base.begin(), base.end(), allowed) &&
               std::all_of(extension.begin(), extension.end(), allowed);
    }

    void reset() {
        suiteOpen = suiteExported = false;
        contactCount = 0;
        if (restoreStarted && sending) restoreFailed = true;
        output.clear();
        argument.clear();
        input = Input::idle;
        echo = ack = false;
        current = staging;
        sending = nullptr;
        received.clear();
        receivePath.clear();
        restoreStarted = false;
        if (contactExport && contactsPath.empty()) clearContactFragments();
        if (writable && !backupCompleted) {
            files.clear();
            used = 0;
            directories = {std::string(root), std::string(staging), std::string(backup)};
            backupStarted = uploadFailed = false;
        }
    }

    bool pending() const { return !output.empty() || (robustDownloads && sending); }

    uint_fast16_t read() {
        if (output.empty()) {
            if (!robustDownloads || !sending) return hostUartNone;
            if (offset < sending->size()) return (*sending)[offset++];
            endTransfer(true);
            return 0; // Robust receive reads one byte after the payload, before END_COMMAND.
        }
        const uint8_t byte = output.front();
        output.pop_front();
        return byte;
    }

    void send(std::string_view text) {
        output.insert(output.end(), text.begin(), text.end());
    }

    std::string_view directory() const { return current; }

    void finish(bool ok) {
        if (echo) {
            send("\n\r");
            send(directory());
            send(">;");
        }
        if (ack) send(ok ? "\x1b" "ACK" : "\x1b" "NAK");
    }

    void write(uint8_t byte) {
        // Leave room for the longest command reply even if the guest stops draining COM1.
        if (output.size() > 16 * 1024) return;
        if (input >= Input::receiveSize) {
            receiveByte(byte);
            return;
        }
        switch (input) {
            case Input::fileSync:
                if (byte == sync) {
                    uint32_t size = sending->size();
                    for (unsigned i = 0; i < 4; ++i) output.push_back(uint8_t(size >> (i * 8)));
                    sendBlock();
                } else {
                    endTransfer(false);
                }
                return;
            case Input::blockAck:
                if (byte == sync) {
                    offset += std::min(blockSize, sending->size() - offset);
                    retries = 0;
                    sendBlock();
                } else if (byte == 1 && retries++ < 3) {
                    sendBlock();
                } else {
                    // A stock XF type 4 probe stops before acknowledging the first block.
                    endTransfer(false, transferType == 4 && offset == 0 && byte == 2);
                }
                return;
            case Input::fileAck:
                endTransfer(byte == 0);
                return;
            case Input::transferType:
                transferType = byte;
                input = Input::transferPath;
                return;
            case Input::transferPath:
                if (byte == 0) startTransfer();
                else if (byte == esc) {
                    input = Input::first;
                    argument.clear();
                }
                else append(byte);
                return;
            default: break;
        }

        if (byte == esc) {
            input = Input::first;
            argument.clear();
            return;
        }
        switch (input) {
            case Input::first:
                command = uint16_t(byte) << 8;
                input = Input::second;
                break;
            case Input::second:
                command |= byte;
                if (command == tag('R', 'B')) {
                    // Let the guest fall back to unframed PCCom.
                    input = Input::idle;
                } else if (command == tag('X', 'F')) {
                    input = Input::transferType;
                } else if (command == tag('A', 'D') || command == tag('E', 'X')) {
                    dispatch();
                } else {
                    input = Input::argument;
                }
                break;
            case Input::argument:
                if (command == tag('R', 'E') || command == tag('F', 'Z')) {
                    if (byte == 0) dispatch();
                    else if (argument.size() < 127) argument.push_back(char(byte));
                    else {
                        input = Input::idle;
                        finish(false);
                    }
                } else if (byte == '!') dispatch();
                else append(byte);
                break;
            default: break;
        }
    }

    void append(uint8_t byte) {
        if (argument.size() == 127 || byte < 32 || byte > 126) {
            input = Input::idle;
            finish(false);
        } else {
            argument.push_back(char(byte));
        }
    }

    static std::string parentDirectory(std::string_view path) {
        const auto slash = path.rfind('\\');
        if (slash == std::string_view::npos) return {};
        return std::string(path.substr(0, std::max<size_t>(3, slash)));
    }

    std::string pathFrom(std::string_view path) const {
        std::string result = current;
        if (path.substr(0, 2) == "C:") path.remove_prefix(2);
        if (!path.empty() && path.front() == '\\') result = root;
        while (!path.empty()) {
            const auto slash = path.find('\\');
            const auto part = path.substr(0, slash);
            if (part == "..") {
                if (result == root) return {};
                result = parentDirectory(result);
            } else if (!part.empty() && part != ".") {
                if (!dosName(part)) return {};
                if (result != root) result += '\\';
                result += part;
                if (result.size() > 127 || std::count(result.begin(), result.end(), '\\') > 8) return {};
            }
            if (slash == path.npos) break;
            path.remove_prefix(slash + 1);
        }
        return result;
    }

    bool changeDirectory(std::string_view path) {
        const auto dest = pathFrom(path);
        if (!directories.count(dest)) {
            if (!writable || !backupStarted || !inBackup(dest)) return false;
            std::vector<std::string> missing;
            for (auto dir = dest; !directories.count(dir); dir = parentDirectory(dir)) {
                if (files.count(dir) || missing.size() + directories.size() >= maxFiles) return false;
                missing.push_back(dir);
            }
            directories.insert(missing.begin(), missing.end());
        }
        current = dest;
        return true;
    }

    static bool inBackup(std::string_view path) { return path.substr(0, backupChild.size()) == backupChild; }

    bool makeDirectory(std::string_view path) {
        const auto dest = pathFrom(path);
        if (!writable || !backupStarted || directories.size() == maxFiles || !inBackup(dest) ||
            !directories.count(parentDirectory(dest)) || files.count(dest)) return false;
        return directories.insert(dest).second;
    }

    // DOS *.* includes files without extensions.
    static bool matches(std::string_view pattern, std::string_view name) {
        if (pattern.empty() || pattern == "*.*") return true;
        size_t p = 0, n = 0, star = pattern.npos, retry = 0;
        while (n < name.size()) {
            if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == name[n])) {
                ++p;
                ++n;
            } else if (p < pattern.size() && pattern[p] == '*') {
                star = p++;
                retry = n;
            } else if (star != pattern.npos) {
                p = star + 1;
                n = ++retry;
            } else {
                return false;
            }
        }
        while (p < pattern.size() && pattern[p] == '*') ++p;
        return p == pattern.size();
    }

    void listEntry(std::string_view name, size_t size, bool isDirectory, bool attributes) {
        send("\n\r");
        send(name);
        send(std::string(14 - name.size(), ' '));
        if (isDirectory) {
            send("<DIR>     ");
        } else {
            const auto field = std::to_string(size);
            send(std::string(10 - field.size(), ' '));
            send(field);
        }
        send(" 01-01-80 12:00a");
        if (attributes) send(isDirectory ? " -d---r " : " a----r *NON-GEOS*");
    }

    static std::string_view lastPart(std::string_view path) {
        const auto lastSlash = path.rfind('\\');
        return lastSlash == path.npos ? path : path.substr(lastSlash + 1);
    }

    bool list(std::string_view path, bool attributes) {
        const auto pattern = lastPart(path);
        const auto dir = pathFrom(path.substr(0, path.size() - pattern.size()));
        if (!directories.count(dir)) return false;
        if (echo) {
            send("\n\rDirectory of ");
            send(dir);
        }
        bool found = false;
        for (const auto& entry : directories) {
            const auto name = lastPart(entry);
            if (entry == dir || parentDirectory(entry) != dir || !matches(pattern, name)) continue;
            found = true;
            if (echo) listEntry(name, 0, true, attributes);
        }
        for (const auto& [entry, bytes] : files) {
            const auto name = lastPart(entry);
            if (parentDirectory(entry) != dir || !matches(pattern, name)) continue;
            found = true;
            if (echo) listEntry(name, bytes.size(), false, attributes);
        }
        return found;
    }

    // CSERV sends *PCCOM001*[OPEN]N9110,%s,%d,%d,%ld as a NUL-terminated remark.
    static bool isSuiteOpen(std::string_view text) {
        constexpr std::string_view prefix = "*PCCOM001*[OPEN]N9110,";
        if (text.substr(0, prefix.size()) != prefix) return false;
        text.remove_prefix(prefix.size());
        const auto comma = text.find(',');
        if (!comma || comma == text.npos ||
            !std::all_of(text.begin(), text.begin() + comma,
                         [](unsigned char c) { return c >= 32 && c <= 126; })) return false;
        const char* next = text.data() + comma;
        const char* end = text.data() + text.size();
        for (unsigned i = 0; i < 3; ++i) {
            if (next == end || *next != ',') return false;
            int32_t value;
            const auto field = std::from_chars(next + 1, end, value);
            if (field.ec != std::errc{}) return false;
            next = field.ptr;
        }
        return next == end;
    }

    void dispatch() {
        if (command == tag('R', 'E')) {
            constexpr std::string_view count = "*PCCOM001*[NUM_OF_TOTAL_CONTACTS:";
            if (isSuiteOpen(argument) || argument == "*PCCOM001*[SYNC_CLOSING]") {
                suiteOpen = isSuiteOpen(argument);
                suiteExported = false;
                contactCount = 0;
            } else if (suiteOpen && argument.compare(0, count.size(), count) == 0) {
                contactCount = 0;
                if (argument.back() == ']') {
                    const char* end = argument.data() + argument.size() - 1;
                    unsigned value = 0;
                    const auto field = std::from_chars(argument.data() + count.size(), end, value);
                    if (field.ec == std::errc{} && field.ptr == end) contactCount = value;
                }
            } else if (suiteOpen && argument == "*PCCOM001*[READY_TO_RECIEVE:OKAY]") {
                suiteExported = true;
            }
        }
        input = Input::idle;
        const auto arg = upper(argument);
        argument.clear();
        bool ok = true;
        switch (command) {
            case tag('E', 'B'):
                if (arg == "ON") {
                    echo = true;
                    send("Echoback = on;\r\n");
                    return;
                }
                ok = arg == "OFF";
                if (ok) echo = false;
                break;
            case tag('A', 'K'):
                ok = arg == "ON" || arg == "OFF";
                if (ok) {
                    ack = arg == "ON";
                    if (restoreCompleted && !ack) restoreAckOff = true;
                }
                if (echo && !ack) send("\n\rAcknowledge = off");
                if (ack && ok) {
                    send("\x1b" "ACK");
                    return;
                }
                break;
            case tag('R', 'E'):
                if (writable && backupStarted && !uploadFailed && !files.empty() &&
                    (arg == "BACKUP IS COMPLETE.\r" || arg == "BACKUP COMPLETE\r" ||
                     arg == "BACKUP FINALIZADO\r")) {
                    backupCompleted = true;
                    readOnly();
                }
                if (!archiveEntries.empty()) {
                    if (arg.rfind("RESTORING ", 0) == 0 || arg.rfind("RESTABLECIENDO ", 0) == 0) {
                        restoreStarted = true;
                        restoreCompleted = false;
                        restoreAckOff = false;
                    } else if (restoreStarted &&
                               (arg == "RESTORE IS COMPLETE.\r" || arg == "RESTORE COMPLETE\r" ||
                                arg == "RESTABLECIMIENTO FINALIZADO\r")) {
                        restoreStarted = false;
                        restoreCompleted = true;
                    }
                }
                break;
            case tag('C', 'D'): ok = changeDirectory(arg); break;
            case tag('M', 'D'): ok = makeDirectory(arg); break;
            case tag('F', 'S'):
                ok = arg.empty() || arg == "C:";
                if (echo && ok) {
                    backupStarted = writable;
                    send(arg);
                    send("> Free space: ");
                    send(std::to_string(remainingBytes()));
                }
                break;
            case tag('F', 'Z'): {
                if (contactExport && arg.compare(0, 11, "*PCCOM001*[") == 0) {
                    if (handleContactExport(arg)) sendFileSize(0);
                    else finish(false);
                    return;
                }
                const auto file = files.find(pathFrom(arg));
                if (file == files.end()) {
                    ok = false;
                    break;
                }
                sendFileSize(uint32_t(file->second.size()));
                return;
            }
            case tag('L', 'S'): ok = list(arg, false); break;
            case tag('L', 'M'): ok = list(arg, true); break;
            case tag('A', 'D'):
                if (echo) send("\n\rC:[FROND]\n\r");
                break;
            case tag('E', 'X'):
                if (restoreStarted) restoreFailed = true;
                reset();
                return;
            default: ok = false; break;
        }
        finish(ok);
    }

    void sendFileSize(uint32_t size) {
        for (unsigned i = 0; i < 4; ++i) output.push_back(uint8_t(size >> (i * 8)));
    }

    static bool contactFragment(std::string_view path) {
        constexpr std::string_view prefix = R"(C:\NSERVER\~EXP)";
        constexpr std::string_view suffix = ".TMP";
        if (path.size() <= prefix.size() + suffix.size() || path.substr(0, prefix.size()) != prefix ||
            path.substr(path.size() - suffix.size()) != suffix) return false;
        const auto digits = path.substr(prefix.size(), path.size() - prefix.size() - suffix.size());
        return std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; });
    }

    void clearContactFragments() {
        for (auto file = files.begin(); file != files.end();) {
            if (!contactFragment(file->first)) {
                ++file;
                continue;
            }
            used -= file->second.size();
            file = files.erase(file);
        }
        contactFragments.clear();
        uploadFailed = false;
    }

    bool handleContactExport(std::string_view arg) {
        const auto end = arg.find(']');
        if (end == arg.npos) return false;
        const auto command = arg.substr(11, end - 11);
        const auto payload = arg.substr(end + 1);
        if (command == "CONCAT_ABORT" && payload.empty()) {
            clearContactFragments();
            return true;
        }
        if (command == "CONCAT_FILE" && payload.empty()) return !uploadFailed;
        if (!contactsPath.empty() || uploadFailed) return false;
        const auto path = pathFrom(payload);
        if (command == "CONCAT_FILE") {
            if (!contactFragment(path) || !files.count(path) ||
                std::find(contactFragments.begin(), contactFragments.end(), path) != contactFragments.end())
                return false;
            contactFragments.push_back(path);
            return true;
        }
        if (command != "CONCAT_MERGE" || payload.empty() || contactFragments.empty() ||
            parentDirectory(path) != staging || files.count(path) || directories.count(path) ||
            contactFragment(path)) return false;
        std::vector<uint8_t> merged;
        for (const auto& fragment : contactFragments) {
            const auto& bytes = files.at(fragment);
            merged.insert(merged.end(), bytes.begin(), bytes.end());
        }
        clearContactFragments();
        used += merged.size();
        files.emplace(path, std::move(merged));
        contactsPath = path;
        return true;
    }

    void startTransfer() {
        auto path = pathFrom(upper(argument));
        argument.clear();
        const auto name = lastPart(path);
        const auto file = files.find(path);
        // Stock probes for optional files and conversion commands even when absent.
        if (restoreStarted && file != files.end() && transferType != 0 && transferType != 4)
            restoreFailed = true;
        if (robustDownloads) {
            if ((transferType != 0 && transferType != 4) || file == files.end()) {
                endTransfer(false);
                return;
            }
            sending = &file->second;
            offset = 0;
            input = Input::idle;
            output.push_back(sync);
            send(name);
            output.push_back(0);
            sendFileSize(uint32_t(sending->size()));
            return;
        }
        output.push_back(sync);
        const bool backupWrite = writable && backupStarted && inBackup(path);
        const bool contactWrite = contactExport && contactsPath.empty() && parentDirectory(path) == staging;
        if (transferType == 1 && (backupWrite || contactWrite) && files.size() < maxFiles &&
            directories.count(parentDirectory(path)) && !directories.count(path) && file == files.end()) {
            receivePath = std::move(path);
            received.clear();
            receiveSize = lengthBytes = retries = 0;
            firstBlock = true;
            input = Input::receiveSize;
            return;
        }
        if (transferType == 1 && (writable || contactExport)) uploadFailed = true;
        if ((transferType != 0 && transferType != 4) || file == files.end()) {
            endTransfer(false);
            return;
        }
        sending = &file->second;
        offset = retries = 0;
        output.push_back(sync);
        output.push_back(1);
        send(name);
        output.push_back(0);
        input = Input::fileSync;
    }

    static uint16_t crcByte(uint16_t crc, uint8_t byte) {
        crc ^= uint16_t(byte) << 8;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = uint16_t((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
        return crc;
    }

    void finishReceive(bool ok) {
        if (ok) {
            if (contactExport && !contactFragment(receivePath)) {
                clearContactFragments();
                contactsPath = receivePath;
            }
            used += received.size();
            files.emplace(std::move(receivePath), std::move(received));
        } else uploadFailed = true;
        received.clear();
        receivePath.clear();
        input = Input::idle;
        output.push_back(ok ? 0 : 2);
    }

    void collectReceiveByte(uint8_t byte) {
        if (receiveCount == receiveBlock.size()) {
            finishReceive(false);
            return;
        }
        receiveBlock[receiveCount++] = byte;
        input = Input::receiveData;
    }

    void finishReceiveBlock() {
        uint16_t crc = 0;
        for (size_t i = 0; i < receiveCount; ++i) crc = crcByte(crc, receiveBlock[i]);
        if (crc != receiveChecksum) {
            if (++retries > 3) {
                finishReceive(false);
                return;
            }
            output.push_back(1);
            input = Input::receiveStart;
            return;
        }
        if (nameBlock) {
            auto length = receiveCount;
            if (length && !receiveBlock[length - 1]) --length;
            const std::string_view name(reinterpret_cast<const char*>(receiveBlock.data()), length);
            if (!firstBlock || upper(name) != lastPart(receivePath)) {
                finishReceive(false);
                return;
            }
        } else {
            if (!receiveCount || receiveCount > receiveSize - received.size()) {
                finishReceive(false);
                return;
            }
            received.insert(received.end(), receiveBlock.begin(), receiveBlock.begin() + receiveCount);
        }
        firstBlock = false;
        retries = 0;
        input = received.size() == receiveSize ? Input::receiveEndLow : Input::receiveStart;
        output.push_back(sync);
    }

    void receiveByte(uint8_t byte) {
        switch (input) {
            case Input::receiveSize:
                receiveSize |= uint32_t(byte) << (lengthBytes * 8);
                if (++lengthBytes == 4) {
                    if (receiveSize > remainingBytes()) finishReceive(false);
                    else input = receiveSize ? Input::receiveStart : Input::receiveEndLow;
                }
                break;
            case Input::receiveStart:
                if (byte != 1 && byte != 7) finishReceive(false);
                else {
                    nameBlock = byte == 7;
                    receiveCount = 0;
                    input = Input::receiveData;
                }
                break;
            case Input::receiveData:
                if (byte == 2) input = Input::receiveCrcLow;
                else if (byte == 3) input = Input::receiveQuoted;
                else if (byte == 1) finishReceive(false);
                else collectReceiveByte(byte);
                break;
            case Input::receiveQuoted:
                if (byte < 4 || byte > 6) finishReceive(false);
                else collectReceiveByte(uint8_t(byte - 3));
                break;
            case Input::receiveCrcLow:
                receiveChecksum = byte;
                input = Input::receiveCrcHigh;
                break;
            case Input::receiveCrcHigh:
                receiveChecksum |= uint16_t(byte) << 8;
                finishReceiveBlock();
                break;
            case Input::receiveEndLow:
                if (byte) finishReceive(false);
                else input = Input::receiveEndHigh;
                break;
            case Input::receiveEndHigh:
                finishReceive(byte == 0);
                break;
            default: break;
        }
    }

    void sendBlock() {
        const auto length = std::min(blockSize, sending->size() - offset);
        if (length == 0) {
            output.insert(output.end(), {0, 0});
            input = Input::fileAck;
            return;
        }
        output.push_back(1);
        uint16_t crc = 0;
        for (size_t i = 0; i < length; ++i) {
            const auto byte = (*sending)[offset + i];
            crc = crcByte(crc, byte);
            if (byte >= 1 && byte <= 3) {
                output.push_back(3);
                output.push_back(byte + 3);
            } else {
                output.push_back(byte);
            }
        }
        output.push_back(2);
        output.push_back(uint8_t(crc));
        output.push_back(uint8_t(crc >> 8));
        input = Input::blockAck;
    }

    void endTransfer(bool ok, bool metadataProbe = false) {
        if (restoreStarted && sending && !ok && !metadataProbe) restoreFailed = true;
        output.push_back(2);
        sending = nullptr;
        input = Input::idle;
        finish(ok);
    }
};

}  // namespace frond::nokiaGeos
