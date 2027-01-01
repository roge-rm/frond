#pragma once

#include "nokia_geos_board.h"
#include "nokia_geos_contacts.h"
#include "nokia_geos_pccom.h"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace frond::nokiaGeos {

inline uint16_t pcComRobustCrc(uint16_t acc, uint8_t byte) {
    acc ^= uint16_t(byte) << 8;
    for (unsigned i = 0; i < 8; ++i)
        acc = uint16_t((acc << 1) ^ ((acc & 0x8000) ? 0x1021 : 0));
    return acc;
}

// A read-only cable session through the stock PCCom monitor.
class PcComQuery {
public:
    enum class Result { pending, complete, failed };

    enum class Session { monitor, suite, contacts };

    explicit PcComQuery(std::string pattern = {}, bool download = false, Session session = Session::monitor)
        : pattern(session == Session::contacts ? "CONTACTS.TXT" : std::move(pattern)),
          download(download), session(session) {}

    static bool validPattern(std::string_view path) {
        return !path.empty() && path.size() <= 120 &&
            path.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-.\\:*?") == path.npos;
    }

    static bool validFile(std::string_view path) {
        return validPattern(path) && path.find_first_of("*?") == path.npos &&
            path.back() != '\\' && path.back() != ':' && path.back() != '.';
    }

    bool attach(Board& board) {
        const SerialHostHooks hooks{
            this, [](void* context) { return static_cast<PcComQuery*>(context)->read(); },
            [](uint_fast16_t byte, void* context) {
                static_cast<PcComQuery*>(context)->receive(uint8_t(byte));
            },
            [](void* context) { return !static_cast<PcComQuery*>(context)->outbound.empty(); },
            [](void* context) { static_cast<PcComQuery*>(context)->stage = Stage::failed; },
            nullptr
        };
        if (!board.setCableHooks(&hooks)) return false;
        board.setCableDsr(false);
        deadline = board.Time() + 60000000000ull;
        return true;
    }

    Result poll(Board& board) {
        const auto now = board.Time();
        if (progress) {
            progress = false;
            deadline = now + timeout;
        }
        const auto uart = board.cableMode();
        if (stage == Stage::waitUart && uart.receive && uart.baud == 19200 &&
            (uart.format & 0xbf) == 3) {
            outbound.push_back(0);
            stage = Stage::nul;
            next = now + delay;
        } else if (stage == Stage::nul && now >= next) {
            board.setCableDsr(true);
            stage = Stage::pulse;
            next = now + delay;
        } else if (stage == Stage::pulse && now >= next) {
            board.setCableDsr(false);
            constexpr std::string_view wake = "hElPmeSp*cK";
            outbound.insert(outbound.end(), wake.begin(), wake.end());
            stage = Stage::startup;
            deadline = now + timeout;
        } else if (stage == Stage::startEcho && !awaitingAck) {
            sendFrame("\x1b" "EBon!");
            stage = Stage::echo;
        } else if (stage == Stage::requestOperation && !awaitingAck) {
            if (session == Session::contacts) {
                sendFrame("\x1b" "AKon!");
                stage = Stage::enableAck;
            } else if (download) {
                sendFrame("\x1b" "XF\x04" + pattern + '\0');
                stage = Stage::fetching;
            } else {
                sendFrame(pattern.empty() ? "\x1b" "AD" : "\x1b" "LM" + pattern + "!");
                stage = Stage::listing;
            }
        } else if (stage == Stage::requestContacts && !awaitingAck) {
            std::string command = "\x1bRE**__MAGIC_SYNC::exportContacts:C:\\NSERVER\\CONTACTS.TXT\n";
            command.push_back(0);
            sendFrame(command);
            stage = Stage::waitExportAck;
        } else if (stage == Stage::disableAck && !awaitingAck) {
            sendFrame("\x1b" "AKoff!");
            stage = Stage::waitPrompt;
        } else if (stage == Stage::drain && outbound.empty() && !awaitingAck && board.cableReceiveEmpty()) {
            stage = Stage::closeEcho;
        } else if (stage == Stage::closeEcho && !awaitingAck) {
            sendFrame("\x1b" "EBoff!");
            stage = Stage::closing;
        }
        if (stage == Stage::complete) return Result::complete;
        if (now >= deadline) stage = Stage::failed;
        return stage == Stage::failed ? Result::failed : Result::pending;
    }

    bool pcSuiteOpen() const { return passive.pcSuiteOpen(); }
    bool isDriveQuery() const { return pattern.empty(); }
    const std::string& resultText() const { return listing; }
    const std::vector<uint8_t>& contents() const { return contentsBuffer; }

private:
    enum class Stage {
        waitUart, nul, pulse, startup, startEcho, echo, requestOperation, listing, fetching, closeEcho, closing,
        enableAck, requestContacts, waitExportAck, disableAck, waitPrompt, exporting, drain, complete, failed
    };
    enum class Frame { idle, data, crc, ackCrc };
    enum class FilePart { start, name, size, data, end, result };

    static constexpr uint8_t marker = 0x95;
    static constexpr uint64_t delay = 100000000;
    static constexpr uint64_t timeout = 10000000000ull;
    static constexpr size_t packetLimit = 4096, listingLimit = 64 * 1024;
    static constexpr size_t fileLimit = 16 * 1024 * 1024;
    Stage stage = Stage::waitUart;
    Frame frame = Frame::idle;
    uint64_t next = 0, deadline = 0;
    uint8_t wakePrefix = 0, sendSequence = 0, receiveSequence = 0, packetSequence = 0;
    bool framed = false, quoted = false, awaitingAck = false, finalReply = false;
    uint16_t runningCrc = 0xffff, packetCrc = 0;
    unsigned crcBytes = 0;
    PcComHost passive;
    std::deque<uint8_t> outbound;
    std::string pattern, payload, reply, listing;
    bool download, progress = false;
    const Session session;
    bool receivedFile = false;
    FilePart filePart = FilePart::start;
    std::string receivedName;
    unsigned sizeBytes = 0;
    uint32_t fileSize = 0;
    std::vector<uint8_t> contentsBuffer;

    uint_fast16_t read() {
        if (outbound.empty()) return hostUartNone;
        const auto byte = outbound.front();
        outbound.pop_front();
        return byte;
    }

    void emitByte(uint8_t byte) {
        outbound.push_back(byte);
        if (byte == marker) outbound.push_back(byte);
    }

    void emitCrc(uint16_t check) {
        emitByte(uint8_t(check));
        emitByte(uint8_t(check >> 8));
    }

    void sendFrame(std::string_view data) {
        outbound.push_back(marker);
        emitByte(sendSequence);
        auto check = pcComRobustCrc(0xffff, sendSequence);
        for (const uint8_t byte : data) {
            emitByte(byte);
            check = pcComRobustCrc(check, byte);
        }
        outbound.push_back(marker);
        emitByte(2);
        emitCrc(pcComRobustCrc(check, 2));
        awaitingAck = true;
    }

    void acknowledge(uint8_t sequence) {
        outbound.push_back(marker);
        emitByte(4 + sequence);
        emitCrc(pcComRobustCrc(0xffff, 4 + sequence));
    }

    void receive(uint8_t byte) {
        if (stage == Stage::complete || stage == Stage::failed) return;
        if (!framed) {
            constexpr std::string_view start = "\x1b" "RB";
            if (byte == uint8_t(start[wakePrefix])) {
                if (++wakePrefix == start.size()) framed = true;
            } else {
                wakePrefix = byte == 0x1b ? 1 : 0;
            }
            return;
        }
        if (!quoted && byte == marker) {
            quoted = true;
            return;
        }
        const bool control = quoted && byte != marker;
        quoted = false;
        if (control && byte <= 1) {
            frame = Frame::data;
            packetSequence = byte;
            payload.clear();
            runningCrc = pcComRobustCrc(0xffff, byte);
        } else if (control && byte == 2 && frame == Frame::data) {
            frame = Frame::crc;
            runningCrc = pcComRobustCrc(runningCrc, byte);
            crcBytes = 0;
        } else if (control && (byte == 4 || byte == 5)) {
            frame = Frame::ackCrc;
            packetSequence = byte - 4;
            runningCrc = pcComRobustCrc(0xffff, byte);
            crcBytes = 0;
        } else if (!control && (frame == Frame::crc || frame == Frame::ackCrc)) {
            if (crcBytes++ == 0) packetCrc = byte;
            else {
                packetCrc |= uint16_t(byte) << 8;
                const auto kind = frame;
                frame = Frame::idle;
                if (packetCrc == runningCrc) {
                    if (kind == Frame::crc) {
                        acknowledge(packetSequence);
                        if (packetSequence == receiveSequence) {
                            receiveSequence ^= 1;
                            acceptPayload();
                        }
                    } else if (awaitingAck && packetSequence == sendSequence) {
                        awaitingAck = false;
                        sendSequence ^= 1;
                        if (stage == Stage::startup && finalReply && session == Session::monitor) stage = Stage::startEcho;
                        else if (stage == Stage::closing) stage = Stage::complete;
                    }
                }
            }
        } else if (!control && frame == Frame::data && payload.size() < packetLimit) {
            payload.push_back(char(byte));
            runningCrc = pcComRobustCrc(runningCrc, byte);
        } else {
            frame = Frame::idle;
        }
    }

    static char foldAscii(char value) {
        return value >= 'a' && value <= 'z' ? char(value - 'a' + 'A') : value;
    }

    bool expectedName() const {
        const auto separator = pattern.find_last_of("\\:");
        const auto basename = std::string_view(pattern).substr(separator == pattern.npos ? 0 : separator + 1);
        return std::equal(receivedName.begin(), receivedName.end(), basename.begin(), basename.end(),
                          [](char got, char wanted) { return foldAscii(got) == foldAscii(wanted); });
    }

    static bool hasDirectoryPrompt(std::string_view text) {
        const auto line = text.find_last_of("\r\n");
        if (line == text.npos) return false;
        const auto prompt = text.substr(line + 1);
        if (prompt.size() < 5 || prompt.substr(prompt.size() - 2) != ">;" ||
            foldAscii(prompt[0]) < 'A' || foldAscii(prompt[0]) > 'Z' ||
            prompt[1] != ':' || prompt[2] != '\\') return false;
        const auto path = prompt.substr(3, prompt.size() - 5);
        return path.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-.\\") == path.npos;
    }

    void acceptFile() {
        for (const uint8_t byte : payload) {
            if (stage != Stage::fetching) {
                stage = Stage::failed;
                return;
            }
            switch (filePart) {
                case FilePart::start:
                    if (byte == 0xff) filePart = FilePart::name;
                    else stage = Stage::failed;
                    break;
                case FilePart::name:
                    if (!byte) {
                        if (expectedName()) filePart = FilePart::size;
                        else stage = Stage::failed;
                    } else if (receivedName.size() == 255) stage = Stage::failed;
                    else receivedName.push_back(char(byte));
                    break;
                case FilePart::size:
                    fileSize |= uint32_t(byte) << (8 * sizeBytes++);
                    if (sizeBytes == 4) {
                        if (fileSize > fileLimit) stage = Stage::failed;
                        else filePart = fileSize ? FilePart::data : FilePart::end;
                    }
                    break;
                case FilePart::data:
                    contentsBuffer.push_back(byte);
                    if (contentsBuffer.size() == fileSize) filePart = FilePart::end;
                    break;
                case FilePart::end:
                    if (byte == 0x80 && session == Session::contacts) {
                        receivedFile = true;
                        stage = Stage::exporting;
                    } else if (byte == 0x80) filePart = FilePart::result;
                    else stage = Stage::failed;
                    break;
                case FilePart::result:
                    stage = byte == 2 ? Stage::closeEcho : Stage::failed;
                    break;
            }
        }
        progress = !payload.empty();
    }

    void acceptPayload() {
        if (stage == Stage::fetching) {
            acceptFile();
            return;
        }
        if (stage == Stage::startup || stage == Stage::exporting) {
            size_t uploadAt = payload.npos;
            const auto response = passive.startupReply(payload, finalReply, stage == Stage::exporting ? &uploadAt : nullptr);
            if (uploadAt != payload.npos) {
                if (receivedFile || !passive.expectedContacts() || !response.empty()) {
                    stage = Stage::failed;
                    return;
                }
                filePart = FilePart::name;
                stage = Stage::fetching;
                payload.erase(0, uploadAt);
                acceptFile();
                return;
            }
            if (!response.empty()) {
                if (awaitingAck) stage = Stage::failed;
                else sendFrame(response);
            }
            if (stage == Stage::startup && session != Session::monitor && finalReply && passive.suiteReady())
                stage = Stage::startEcho;
            if (stage == Stage::exporting && passive.exportReady()) {
                const auto records = receivedFile && !contentsBuffer.empty()
                    ? parseContactExport({reinterpret_cast<const char*>(contentsBuffer.data()), contentsBuffer.size()})
                    : std::nullopt;
                stage = records && records->size() == passive.expectedContacts() ? Stage::drain : Stage::failed;
            }
            progress = !payload.empty();
            return;
        }
        if (stage == Stage::enableAck || stage == Stage::waitExportAck) {
            if (payload.size() > packetLimit - reply.size()) { stage = Stage::failed; return; }
            reply += payload;
            if (reply.find("\x1b" "NAK") != reply.npos) {
                stage = Stage::failed;
                return;
            }
            if (reply.size() >= 4 && reply.compare(reply.size() - 4, 4, "\x1b" "ACK") == 0) {
                stage = stage == Stage::enableAck ? Stage::requestContacts : Stage::disableAck;
                reply.clear();
            }
            return;
        }
        if (stage != Stage::echo && stage != Stage::listing && stage != Stage::waitPrompt) return;
        if (payload.size() > listingLimit - reply.size()) {
            stage = Stage::failed;
            return;
        }
        progress = !payload.empty();
        reply += payload;
        if (!hasDirectoryPrompt(reply)) return;
        if (stage == Stage::waitPrompt) {
            stage = Stage::exporting;
        } else if (stage == Stage::echo) {
            if (reply.find("Echoback = on") == std::string::npos) stage = Stage::failed;
            else stage = Stage::requestOperation;
        } else {
            if (isDriveQuery() && reply.find(":[") == std::string::npos) stage = Stage::failed;
            else {
                listing = std::move(reply);
                stage = Stage::closeEcho;
            }
        }
        reply.clear();
    }
};

} // namespace frond::nokiaGeos
