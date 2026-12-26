#ifndef FROND_CF_ATA_H
#define FROND_CF_ATA_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string_view>

// CompactFlash ATA task file and PIO transfers, shared by the PC Card controllers.
class CfAta {
public:
    static constexpr unsigned sectorBytes = 512;
    static constexpr uint32_t maxSectors = 1u << 28;

    struct Bus {
        uint32_t sectors;
        bool writable;
        bool removable;
        void* context;
        bool (*read)(void*, uint32_t, uint8_t*);
        bool (*write)(void*, uint32_t, const uint8_t*);
        bool (*flush)(void*);
        void (*irqChanged)(void*);
        void (*deferRead)(void*) = nullptr;
        bool legacyCapacity = false;
        const char* model = nullptr;  // the IDENTIFY model name, or Frond's own
        bool diskCommands = false;   // takes STANDBY, IDLE, SLEEP and the drive settings in SET FEATURES

        void NotifyIrq() const { if (irqChanged) irqChanged(context); }
    };

    // The socket supplies the address decoding and notifies its own controller on pin changes.
    void Access(const Bus& bus, uint32_t reg, unsigned size, bool write, uint8_t* bytes) {
        if (reg == 0 || reg == 8 || reg == 9) {
            if (drive & 0x10) {
                if (!write) std::memset(bytes, 0xff, size);
            } else {
                DataAccess(bus, size, write, bytes);
            }
        } else if (write) {
            WriteRegister(bus, reg, bytes[0]);
        } else {
            std::memset(bytes, 0, size);
            bytes[0] = ReadRegister(bus, reg);
        }
    }

    void AbortWrite(const Bus& bus) {
        if (Writing()) Complete(bus, ataAbort);
    }

    bool Writing() const { return transfer == uint8_t(Transfer::write); }
    bool Reading() const { return transfer == uint8_t(Transfer::read); }
    bool WaitingToRead() const { return Reading() && (status & driveBusy); }
    void FinishReadDelay(const Bus& bus) {
        if (WaitingToRead()) ReadySector(bus, true);
    }
    // Bytes a data register read can take from the sector buffer before the sector ends (0 when a read
    // returns no data).
    unsigned ReadableBytes() const {
        const bool reading = Reading() || transfer == uint8_t(Transfer::identify);
        return reading && !(status & driveBusy) && !(drive & 0x10) && position < sectorBytes ? sectorBytes - position : 0;
    }
    unsigned ReadBufferedHalfwords(uint16_t* words, unsigned count) {
        // Leave the last read to load the next sector and update INTRQ.
        const unsigned bytes = ReadableBytes();
        if (bytes <= 2) return 0;
        count = std::min(count, (bytes - 1) / 2);
        for (unsigned i = 0; i < count; ++i) {
            words[i] = uint16_t(data[position] | (data[position + 1] << 8));
            position += 2;
        }
        return count;
    }

    bool Irq() const { return irq && !(control & (disableIrq | softwareReset)); }
    bool PendingIrq() const { return irq; }

    bool ValidTransfer(uint32_t sectors) const {
        if (transfer > uint8_t(Transfer::write) || position >= sectorBytes ||
            !blockSize || blockSize > maxMultiple || inBlock >= blockSize)
            return false;
        if (transfer != uint8_t(Transfer::read) && transfer != uint8_t(Transfer::write))
            return true;
        return remaining && remaining <= 256 && lba < sectors &&
               remaining <= sectors - lba;
    }

    template <typename T>
    void SaveLoad(T& chunk) {
        chunk.Do8(features).Do8(error).Do8(count).Do8(sector)
            .Do8(cylinderLow).Do8(cylinderHigh).Do8(drive).Do8(status).Do8(control)
            .Do8(multiple).Do8(transfer).Do8(blockSize).Do8(inBlock)
            .Do16(position).Do16(remaining).Do32(lba).DoBool(irq)
            .DoBuffer(data.data(), data.size());
    }

private:
    static constexpr uint8_t driveBusy = 0x80, driveReady = 0x40, driveSeekDone = 0x10;
    static constexpr uint8_t driveDrq = 0x08, driveError = 0x01;
    static constexpr uint8_t ataAbort = 0x04, ataIdNotFound = 0x10, ataUncorrectable = 0x40;
    static constexpr uint8_t disableIrq = 0x02, softwareReset = 0x04;
    static constexpr uint32_t cylinderSectors = 16 * 63;
    static constexpr uint8_t maxMultiple = 16;
    enum class Transfer : uint8_t { none, identify, read, write };

    uint8_t features = 0;
    uint8_t error = 1;
    uint8_t count = 1;
    uint8_t sector = 1;
    uint8_t cylinderLow = 0;
    uint8_t cylinderHigh = 0;
    uint8_t drive = 0xa0;
    uint8_t status = driveReady | driveSeekDone;
    uint8_t control = 0;
    uint8_t multiple = 0;
    uint8_t transfer = uint8_t(Transfer::none);
    uint8_t blockSize = 1;
    uint8_t inBlock = 0;
    uint16_t position = 0;
    uint16_t remaining = 0;
    uint32_t lba = 0;
    bool irq = false;
    std::array<uint8_t, sectorBytes> data{};

    void identifyWord(unsigned word, uint16_t value) {
        data[2 * word] = uint8_t(value);
        data[2 * word + 1] = uint8_t(value >> 8);
    }

    void identifyString(unsigned word, unsigned bytes, std::string_view text) {
        for (unsigned i = 0; i < bytes; ++i)
            data[2 * word + (i ^ 1)] = i < text.size() ? text[i] : ' ';
    }

    void Complete(const Bus& bus, uint8_t result = 0) {
        transfer = uint8_t(Transfer::none);
        remaining = position = 0;
        error = result;
        status = driveReady | driveSeekDone | (error ? driveError : 0);
        irq = true;
        bus.NotifyIrq();
    }

    void Identify(const Bus& bus) {
        data.fill(0);
        const uint16_t cylinders = std::clamp(bus.sectors / cylinderSectors, 1u, 16383u);
        const uint32_t chsSectors = cylinders * cylinderSectors;
        identifyWord(0, 0x848a);  // CompactFlash ATA device
        identifyWord(1, cylinders);
        identifyWord(3, 16);
        identifyWord(6, 63);
        if (bus.legacyCapacity) {
            identifyWord(7, bus.sectors >> 16);
            identifyWord(8, bus.sectors);
        }
        identifyString(10, 20, bus.removable ? "00000002" : "00000001");
        identifyString(23, 8, "1.0");
        identifyString(27, 40, bus.model ? bus.model : bus.removable ? "Frond CompactFlash" : "Frond Microdrive");
        identifyWord(47, 0x8000 | maxMultiple);
        identifyWord(49, 1 << 9);  // LBA
        identifyWord(51, 2 << 8);  // PIO mode 2
        identifyWord(53, 1);
        identifyWord(54, cylinders);
        identifyWord(55, 16);
        identifyWord(56, 63);
        identifyWord(57, chsSectors);
        identifyWord(58, chsSectors >> 16);
        identifyWord(59, 0x100 | multiple);
        identifyWord(60, bus.sectors);
        identifyWord(61, bus.sectors >> 16);
        identifyWord(80, 0x001e);  // ATA-1 through ATA-4
        transfer = uint8_t(Transfer::identify);
        position = 0;
        status = driveReady | driveSeekDone | driveDrq;
        irq = true;
        bus.NotifyIrq();
    }

    uint32_t CurrentLba() const {
        const uint32_t cylinder = uint16_t(cylinderHigh) << 8 | cylinderLow;
        const uint32_t head = drive & 0x0f;
        if (drive & 0x40) return (head << 24) | (cylinder << 8) | sector;
        if (!sector || sector > 63) return maxSectors;
        return cylinder * cylinderSectors + head * 63 + sector - 1;
    }

    void Advance() {
        if (!--remaining) return;
        ++lba;
        --count;
        if (drive & 0x40) {
            sector = lba;
            cylinderLow = lba >> 8;
            cylinderHigh = lba >> 16;
            drive = (drive & 0xf0) | (lba >> 24);
        } else {
            const auto cylinder = lba / cylinderSectors;
            cylinderLow = cylinder;
            cylinderHigh = cylinder >> 8;
            drive = (drive & 0xf0) | (lba / 63 % 16);
            sector = lba % 63 + 1;
        }
    }

    void BeginSector(const Bus& bus, bool interrupt) {
        position = 0;
        if (interrupt && bus.deferRead && transfer == uint8_t(Transfer::read)) {
            status = driveBusy;
            irq = false;
            bus.NotifyIrq();
            bus.deferRead(bus.context);
            return;
        }
        ReadySector(bus, interrupt);
    }

    void ReadySector(const Bus& bus, bool interrupt) {
        if (transfer == uint8_t(Transfer::read) && !bus.read(bus.context, lba, data.data())) {
            Complete(bus, ataUncorrectable);
            return;
        }
        status = driveReady | driveSeekDone | driveDrq;
        if (interrupt) {
            irq = true;
            bus.NotifyIrq();
        }
    }

    void FinishSector(const Bus& bus) {
        if (transfer == uint8_t(Transfer::identify)) {
            transfer = uint8_t(Transfer::none);
            position = 0;
            status = driveReady | driveSeekDone;
            return;
        }
        const bool write = transfer == uint8_t(Transfer::write);
        if (write && !bus.write(bus.context, lba, data.data())) {
            Complete(bus, ataUncorrectable);
            return;
        }
        Advance();
        if (!remaining) {
            transfer = uint8_t(Transfer::none);
            position = 0;
            status = driveReady | driveSeekDone;
            count = 0;
            if (write) {
                irq = true;
                bus.NotifyIrq();
            }
            return;
        }
        const bool newBlock = ++inBlock == blockSize;
        if (newBlock) inBlock = 0;
        BeginSector(bus, newBlock);
    }

    void StartTransfer(const Bus& bus, bool write, bool multiBlock) {
        const auto start = CurrentLba();
        const unsigned length = count ? count : 256;
        if ((write && !bus.writable) || (multiBlock && !multiple)) {
            Complete(bus, ataAbort);
            return;
        }
        if (start >= bus.sectors || length > bus.sectors - start) {
            Complete(bus, ataIdNotFound);
            return;
        }
        lba = start;
        remaining = length;
        inBlock = 0;
        blockSize = multiBlock ? multiple : 1;
        transfer = uint8_t(write ? Transfer::write : Transfer::read);
        BeginSector(bus, !write);
    }

    // Write cache, power management, look-ahead and power-on defaults. They change nothing here.
    static bool DiskFeature(uint8_t feature) {
        switch (feature) {
            case 0x02: case 0x05: case 0x55: case 0x66: case 0x82: case 0x85: case 0xaa: case 0xcc: return true;
            default: return false;
        }
    }

    void Command(const Bus& bus, uint8_t op) {
        irq = false;
        error = 0;
        bus.NotifyIrq();

        switch (op) {
            case 0xec:
                Identify(bus);
                break;
            case 0x20: case 0x21:
                StartTransfer(bus, false, false);
                break;
            case 0x30: case 0x31:
                StartTransfer(bus, true, false);
                break;
            case 0xc4:
                StartTransfer(bus, false, true);
                break;
            case 0xc5:
                StartTransfer(bus, true, true);
                break;
            case 0xc6:  // SET MULTIPLE MODE
                if (count <= maxMultiple && !(count & (count - 1))) {
                    multiple = count;
                    Complete(bus);
                } else {
                    Complete(bus, ataAbort);
                }
                break;
            case 0x40: case 0x41: {  // READ VERIFY
                const auto start = CurrentLba();
                const unsigned length = count ? count : 256;
                Complete(bus, start < bus.sectors && length <= bus.sectors - start ? 0 : ataIdNotFound);
                break;
            }
            case 0xe7:  // FLUSH CACHE
                Complete(bus, bus.flush(bus.context) ? 0 : ataUncorrectable);
                break;
            case 0xe5:  // CHECK POWER MODE
                count = 0xff;
                Complete(bus);
                break;
            case 0x90:  // EXECUTE DEVICE DIAGNOSTIC: passed, code 1 in the error register with ERR clear
                count = sector = 1;
                cylinderLow = cylinderHigh = 0;
                Complete(bus);
                error = 0x01;
                break;
            case 0x10: case 0x70: case 0x91:  // RECALIBRATE, SEEK, INITIALIZE DEVICE PARAMETERS
                Complete(bus);
                break;
            case 0xef:  // SET FEATURES, PIO transfer mode
                if (bus.diskCommands && DiskFeature(features)) {
                    Complete(bus);
                    break;
                }
                Complete(bus, features == 0x03 && (count <= 1 || (count >= 8 && count <= 12))
                             ? 0 : ataAbort);
                break;
            case 0xe0: case 0xe1: case 0xe2: case 0xe3: case 0xe6:  // STANDBY, IDLE, SLEEP
                Complete(bus, bus.diskCommands ? 0 : ataAbort);
                break;
            default:
                Complete(bus, ataAbort);
                break;
        }
    }

    void DataAccess(const Bus& bus, unsigned size, bool write, uint8_t* bytes) {
        while (size) {
            const auto direction = Transfer(transfer);
            if ((status & driveBusy) || (write && direction != Transfer::write) ||
                (!write && direction != Transfer::identify && direction != Transfer::read)) {
                if (!write) std::memset(bytes, 0xff, size);
                return;
            }
            const unsigned length = std::min(size, sectorBytes - position);
            auto* sectorData = data.data() + position;
            if (write) std::memcpy(sectorData, bytes, length);
            else std::memcpy(bytes, sectorData, length);
            position += length;
            if (position == sectorBytes) FinishSector(bus);
            bytes += length;
            size -= length;
        }
    }

    uint8_t ReadRegister(const Bus& bus, uint32_t reg) {
        if (reg == 7) {
            irq = false;
            bus.NotifyIrq();
        }
        if (drive & 0x10) return reg == 7 || reg == 0xe ? 0 : 0xff;
        if (control & softwareReset) return driveBusy;
        switch (reg) {
            case 1: case 0xd: return error;
            case 2: return count;
            case 3: return sector;
            case 4: return cylinderLow;
            case 5: return cylinderHigh;
            case 6: return drive;
            case 7: case 0xe: return status;
            case 0xf: return 0xc2 | (((~unsigned(drive)) << 2) & 0x3c);
            default: return 0xff;
        }
    }

    void WriteRegister(const Bus& bus, uint32_t reg, uint8_t value) {
        if (reg == 0xe) {
            if ((control ^ value) & softwareReset) {
                *this = {};
                bus.NotifyIrq();
            }
            control = value;
            bus.NotifyIrq();
        } else if (WaitingToRead()) {
            return;
        } else if (reg == 6) {
            drive = value;
        } else if (!(control & softwareReset) && !(drive & 0x10)) {
            switch (reg) {
                case 1: case 0xd: features = value; break;
                case 2: count = value; break;
                case 3: sector = value; break;
                case 4: cylinderLow = value; break;
                case 5: cylinderHigh = value; break;
                case 7: Command(bus, value); break;
            }
        }
    }
};

struct CfConfig {
    static constexpr uint32_t base = 0x200;
    uint8_t option = 0, status = 0, pins = 0, copy = 0;

    bool ResetAsserted() const { return option & 0x80; }
    uint8_t IoMode() const { return option & 0x3f; }

    uint8_t Attribute(uint32_t offset, bool write, uint8_t value, bool powered, bool ready,
                      bool rawIrq, bool microdrive = false, bool primaryModes = false,
                      bool includeManufacturer = false) {
        if (!powered || (offset & 1)) return 0xff;
        switch (offset) {
            case base:
                if (write) option = value;
                return option;
            case base + 2:
                if (write) status = value & 0x74;
                return status | (rawIrq ? 0x02 : 0);
            case base + 4:
                if (write) pins = value & 0x02;
                return pins | (ready ? 0x20 : 0);
            case base + 6:
                if (write) copy = value & 0x0f;
                return copy;
            default:
                if (ready) {
                    auto index = offset / 2;
                    if (microdrive && index < sizeof(microdriveCis)) return microdriveCis[index];
                    if (!microdrive && primaryModes) {
                        constexpr auto tail = sizeof(compactFlashCisPrimary) - 3;
                        if (includeManufacturer && index >= tail) {
                            if (index - tail < sizeof(compactFlashManufacturer))
                                return compactFlashManufacturer[index - tail];
                            index -= sizeof(compactFlashManufacturer);
                        }
                        if (index < sizeof(compactFlashCisPrimary)) return compactFlashCisPrimary[index];
                    }
                    if (!microdrive && !primaryModes && index < sizeof(compactFlashCis))
                        return compactFlashCis[index];
                }
                return 0xff;
        }
    }

    template <typename T>
    void SaveLoad(T& chunk) {
        chunk.Do8(option).Do8(status).Do8(pins).Do8(copy);
    }

private:
    // CF fixed-disk, flat 16-port I/O mode. Attribute bytes appear at even bus addresses.
    static constexpr uint8_t microdriveCis[] = {
        0x01, 3, 0xdb, 0x01, 0xff,  // DEVICE, 2 KiB function-specific
        0x15, 22, 4, 1, 'H','I','T','A','C','H','I', 0,
                        'm','i','c','r','o','d','r','i','v','e', 0, 0xff,
        0x21, 2, 4, 1,              // FUNCID, fixed disk
        0x22, 2, 1, 1,              // FUNCE, ATA interface
        0x1a, 5, 1, 1, 0, 2, 0x0f, // CONFIG, registers at 0x200
        0x1b, 8, 0xc1, 0x41, 0x19, 1, 0xb5, 0x1e, 0x64, 0x20, // CFTABLE, 3.3 V, level IRQ
        0x14, 0,                   // NO_LINK
        0xff,
    };

    static constexpr uint8_t compactFlashCis[] = {
        0x01, 3, 0xdb, 0x01, 0xff,
        0x18, 2, 0xdf, 1,          // IDE device identity read by the 5mx Pro bootloader
        0x15, 22, 4, 1, 'F','r','o','n','d', 0,
                        'C','o','m','p','a','c','t','F','l','a','s','h', 0, 0xff,
        0x21, 2, 4, 1,
        0x22, 2, 1, 1,
        0x1a, 5, 1, 1, 0, 2, 0x0f,
        0x1b, 8, 0xc1, 0x41, 0x19, 1, 0xb5, 0x1e, 0x64, 0x20,
        0x14, 0,
        0xff,
    };

    static constexpr uint8_t compactFlashManufacturer[] = {0x20, 4, 0, 0, 1, 0};

    // The same card listing the primary (0x1f0, 0x3f6) and secondary (0x170, 0x376) I/O modes after the
    // contiguous one, like real CF cards. Sharp's MAINTE only takes an entry with an I/O address range.
    static constexpr uint8_t compactFlashCisPrimary[] = {
        0x01, 3, 0xdb, 0x01, 0xff,
        0x18, 2, 0xdf, 1,
        0x15, 22, 4, 1, 'F','r','o','n','d', 0,
                        'C','o','m','p','a','c','t','F','l','a','s','h', 0, 0xff,
        0x21, 2, 4, 1,
        0x22, 2, 1, 1,
        0x1a, 5, 1, 3, 0, 2, 0x0f,
        0x1b, 8, 0xc1, 0x41, 0x19, 1, 0xb5, 0x1e, 0x64, 0x20,
        0x1b, 15, 0xc2, 0x41, 0x19, 1, 0xb5, 0x1e, 0xea, 0x61, 0xf0, 0x01, 0x07, 0xf6, 0x03, 0x01, 0x20,
        0x1b, 15, 0xc3, 0x41, 0x19, 1, 0xb5, 0x1e, 0xea, 0x61, 0x70, 0x01, 0x07, 0x76, 0x03, 0x01, 0x20,
        0x14, 0,
        0xff,
    };
};

#endif
