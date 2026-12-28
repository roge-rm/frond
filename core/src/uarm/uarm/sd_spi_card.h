#ifndef FROND_SD_SPI_CARD_H
#define FROND_SD_SPI_CARD_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

#include "CPCrc.h"
#include "sdcard.h"
#include "vSD.h"

// Standard-capacity SD card on the SPI bus, backed by the first SD slot.
struct SdSpiCard {
    enum Transfer : uint8_t { command, readMultiple, writeSingle, writeMultiple };
    static constexpr uint8_t idleBit = 1, illegal = 4, crcError = 8, addressError = 32, parameterError = 64;
    static constexpr uint8_t dataToken = 0xfe, multiWriteToken = 0xfc, stopToken = 0xfd;

    uint32_t sectors = 0;
    std::array<char, SD_CARD_ID_MAX_LEN + 1> id{};
    bool writeProtected = false;
    bool legacyMultiWriteToken = false;

    bool idle = true, app = false, checkCrc = false, receiving = false;
    uint8_t transfer = command, writeStatus = 0;
    uint32_t block = 0;
    std::array<uint8_t, 6> packet{};
    uint8_t packetSize = 0;
    std::array<uint8_t, SD_SECTOR_SIZE + 2> writeData{};
    uint16_t written = 0;
    std::array<uint8_t, SD_SECTOR_SIZE + 8> reply{};
    uint16_t replyPos = 0, replySize = 0;

    void deselect() {
        packetSize = written = replyPos = replySize = 0;
        transfer = command;
        receiving = false;
    }

    void reset() {
        deselect();
        idle = true;
        app = checkCrc = false;
        block = writeStatus = 0;
    }

    void put(uint8_t byte) { reply[replySize++] = byte; }

    void status(uint8_t error = 0) {
        put(0xff);
        put((idle ? idleBit : 0) | error);
    }

    void data(const uint8_t* bytes, unsigned size) {
        put(0xff);
        put(dataToken);
        std::copy_n(bytes, size, reply.begin() + replySize);
        replySize += size;
        const auto checksum = crc::sdCRC16(bytes, size);
        put(checksum >> 8);
        put(checksum);
    }

    bool matchesStore() const {
        return sdCardSectorCount() == sectors && std::strcmp(sdCardGetId(), id.data()) == 0;
    }

    void readBlock() {
        std::array<uint8_t, SD_SECTOR_SIZE> bytes;
        if (block >= sectors || !matchesStore() || !sdCardRead(block, bytes.data())) {
            put(0xff);
            put(0x08);
            return;
        }
        ++block;
        data(bytes.data(), bytes.size());
    }

    void finishWrite() {
        const auto bytes = writeData.data();
        const auto checksum = uint16_t(bytes[SD_SECTOR_SIZE] << 8 | bytes[SD_SECTOR_SIZE + 1]);
        if (checkCrc && checksum != crc::sdCRC16(bytes, SD_SECTOR_SIZE)) {
            put(0x0b);
        } else if (writeProtected || block >= sectors || !matchesStore() || !sdCardWrite(block, bytes)) {
            writeStatus = writeProtected ? 0x20 : 0x04;
            put(0x0d);
        } else {
            ++block;
            writeStatus = 0;
            put(0x05);
            put(0);
        }
        if (transfer == writeSingle) transfer = command;
        receiving = false;
        written = 0;
    }

    void runCommand() {
        const auto cmd = packet[0] & 63;
        const uint32_t arg = uint32_t(packet[1]) << 24 | uint32_t(packet[2]) << 16 |
                             uint32_t(packet[3]) << 8 | packet[4];
        const bool application = app;
        app = false;
        if (!(packet[5] & 1) ||
            ((checkCrc || cmd == 0 || cmd == 8) && vsdCRC7(packet.data(), 5) != packet[5])) {
            status(crcError);
            return;
        }

        if (application) {
            if (cmd == 41) {
                idle = false;
                status();
            } else if (!idle && (cmd == 13 || cmd == 51)) {
                // SD status and SCR for a standard-capacity card.
                std::array<uint8_t, 64> info{};
                if (cmd == 13) info[10] = 0x10;
                else { info[0] = 1; info[1] = 5; }
                status();
                if (cmd == 13) put(0);
                data(info.data(), cmd == 13 ? info.size() : 8);
            } else {
                status(!idle && (cmd == 23 || cmd == 42) ? 0 : illegal);
            }
            return;
        }

        switch (cmd) {
            case 0:
                reset();
                status();
                return;
            case 55:
                app = true;
                status();
                return;
            case 58:
                status();
                put(idle ? 0 : 0x80);
                put(0xff);
                put(0x80);
                put(0);
                return;
            case 59:
                checkCrc = arg & 1;
                status();
                return;
            default:
                break;
        }

        if (idle) {
            status(illegal);
            return;
        }
        switch (cmd) {
            case 9:
            case 10: {
                std::array<uint8_t, 16> reg{};
                if (cmd == 9) {
                    vsdSDSCGeometry(sectors, reg.data());
                    if (writeProtected) reg[14] |= 0x10;
                } else {
                    vsdSDIdentity(reg.data());
                }
                reg[15] = vsdCRC7(reg.data(), 15);
                status();
                data(reg.data(), reg.size());
                break;
            }
            case 12:
                transfer = command;
                status();
                put(0);
                break;
            case 13:
                status();
                put(writeStatus);
                break;
            case 16:
                status(arg == SD_SECTOR_SIZE ? 0 : parameterError);
                break;
            case 17:
            case 18:
            case 24:
            case 25:
                if (arg % SD_SECTOR_SIZE || arg / SD_SECTOR_SIZE >= sectors) {
                    status(addressError);
                    break;
                }
                block = arg / SD_SECTOR_SIZE;
                status();
                if (cmd == 17 || cmd == 18) {
                    transfer = cmd == 18 ? readMultiple : command;
                    readBlock();
                } else {
                    transfer = cmd == 25 ? writeMultiple : writeSingle;
                }
                break;
            default:
                status(illegal);
                break;
        }
    }

    void commandByte(uint8_t byte) {
        packet[packetSize++] = byte;
        if (packetSize != packet.size()) return;
        packetSize = 0;
        if (transfer == readMultiple && packet[0] == (0x40 | 12))
            replyPos = replySize = 0;
        runCommand();
    }

    uint8_t exchange(uint8_t byte) {
        if (replyPos < replySize) {
            const auto result = reply[replyPos++];
            if (replyPos == replySize) replyPos = replySize = 0;
            // CMD12 can arrive on MOSI while a read block is still on MISO.
            if (transfer == readMultiple && (packetSize || byte == (0x40 | 12))) commandByte(byte);
            return result;
        }
        if (receiving) {
            writeData[written++] = byte;
            if (written == writeData.size()) finishWrite();
        } else if (transfer == writeSingle || transfer == writeMultiple) {
            const bool start = transfer == writeSingle ? byte == dataToken :
                               byte == multiWriteToken || (legacyMultiWriteToken && byte == dataToken);
            if (start) receiving = true;
            else if (transfer == writeMultiple && byte == stopToken) {
                transfer = command;
                put(0);
            }
        } else if (packetSize || (byte & 0xc0) == 0x40) {
            commandByte(byte);
        } else if (transfer == readMultiple && byte == 0xff) {
            readBlock();
        }
        return 0xff;
    }

    template <class Helper>
    void state(Helper& h) {
        h.Do32(sectors).DoBuffer(id.data(), id.size()).Do32(block)
            .DoBool(idle).DoBool(app).DoBool(checkCrc).DoBool(receiving)
            .Do8(transfer).Do8(writeStatus).Do8(packetSize)
            .Do16(written).Do16(replyPos).Do16(replySize)
            .DoBuffer(packet.data(), packet.size())
            .DoBuffer(writeData.data(), writeData.size())
            .DoBuffer(reply.data(), reply.size());
    }

    bool valid() const {
        return !id.back() && sectors <= 4194304 && block <= sectors && transfer <= writeMultiple &&
               packetSize < packet.size() && written < writeData.size() &&
               (!packetSize || ((packet[0] & 0xc0) == 0x40 && transfer <= readMultiple &&
                               (!replySize || (transfer == readMultiple && packet[0] == (0x40 | 12))))) &&
               (!receiving || transfer == writeSingle || transfer == writeMultiple) &&
               (receiving || !written) && replySize <= reply.size() &&
               (!replySize ? !replyPos : replyPos < replySize);
    }
};

#endif
