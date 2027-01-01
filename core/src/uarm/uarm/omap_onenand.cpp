#include "omap_onenand.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <utility>

#include "memory_buffer.h"
#include "nand.h"

namespace {
constexpr uint16_t manufacturer = 0x00ec, device = 0x0040;
constexpr uint16_t irqMaster = 0x8000, irqRead = 0x0080, irqWrite = 0x0040, irqErase = 0x0020, irqReset = 0x0010;
constexpr uint16_t error = 0x0400, lockError = 0x4000;
constexpr uint16_t irqHigh = 0x0040, irqOutput = 0x0020;

constexpr uint16_t regStart = 0xf100, regStartBuffer = 0xf200, regCommand = 0xf220;
constexpr uint16_t regConfig1 = 0xf221, regConfig2 = 0xf222, regStatus = 0xf240, regInterrupt = 0xf241;
constexpr uint16_t regStartBlock = 0xf24c, regProtection = 0xf24e;

constexpr uint16_t load = 0x00, loadSpare = 0x13, program = 0x80, programSpare = 0x1a, erase = 0x94;
constexpr uint16_t lock = 0x2a, lockTight = 0x2c, unlock = 0x23, unlockAll = 0x27;
constexpr uint16_t accessOtp = 0x65, nandReset = 0xf0, hotReset = 0xf3, readIdentification = 0x90;
constexpr uint16_t bootLoad = 0xe0;

constexpr unsigned sectorBytes = 512, sectorSpare = 16, sectorsPerPage = OmapOneNand::pageBytes / sectorBytes;
constexpr uint32_t bootSpareBase = 0x10000, dataMainBase = 0x00400, dataSpareBase = 0x10020;

// Twelve pairs of column and row parity bits per 512-byte sector.
void mainEcc(const uint8_t* data, uint8_t* dest) {
    unsigned indexParity = 0;
    uint8_t columns = 0;
    for (unsigned i = 0; i < sectorBytes; ++i) {
        columns ^= data[i];
        if (__builtin_parity(data[i])) indexParity ^= i << 3;
    }
    for (unsigned bit = 0; bit < 8; ++bit)
        if (columns & (1u << bit)) indexParity ^= bit;
    const unsigned parity = __builtin_parity(columns);
    unsigned ecc = 0xffffff;
    for (unsigned i = 0; i < 12; ++i) {
        const unsigned odd = (indexParity >> i) & 1;
        ecc ^= ((odd << 1) | (odd ^ parity)) << (2 * i);
    }
    for (unsigned i = 0; i < 3; ++i) dest[i] = ecc >> (8 * i);
}

bool within(uint32_t offset, unsigned size, uint32_t base, unsigned length) {
    return offset >= base && size <= length && offset - base <= length - size;
}

uint16_t readHalfword(const uint8_t* bytes) {
    return uint16_t(bytes[0] | (uint16_t(bytes[1]) << 8));
}
} // namespace

OmapOneNand::OmapOneNand(std::vector<uint8_t> raw, std::vector<uint8_t> otpRaw)
    : image(std::move(raw)), otp(std::move(otpRaw)) {
    if ((!image.empty() && image.size() != rawBytes) || (!otp.empty() && otp.size() != otpBytes))
        throw std::invalid_argument("Invalid OneNAND image size");

    init(image.empty() ? nullptr : image.data());
}

OmapOneNand::OmapOneNand(uint8_t* raw) { init(raw); }

void OmapOneNand::init(uint8_t* raw) {
    constexpr NandSpecs specs{rawPageBytes, blocks, 6, 0, 0, {}};
    MemoryBuffer page{};
    page.buffer = transfer.data();
    page.size = transfer.size();
    nand = nandInit(raw, &page, {[](void*, uint32_t) {}, nullptr}, rawBytes, &specs, nullptr, nullptr);
    nandPeriodic(nand);
    reset(true);
}

OmapOneNand::~OmapOneNand() { nandDestroy(nand); }

void OmapOneNand::reset(bool powerOn) {
    pendingErase.fill(blocks);
    readId = otpMode = bootLoadPending = false;
    status = lastCommand = startBuffer = startBlock = sysConfig2 = 0;
    addresses.fill(0);
    if (powerOn) {
        sysConfig1 = 0x40c0;
        protection.fill(Protection::locked);
        mainWindow.fill(0xff);
        bootSpare.fill(0xff);
        if (nandReadRawPage(nand, 0, transfer.data())) {
            std::copy_n(transfer.data(), bootMainBytes, mainWindow.data());
            std::copy_n(transfer.data() + pageBytes, bootSpare.size(), bootSpare.data());
        }
        for (auto& bank : dataSpare) bank.fill(0xff);
    } else {
        // Interface polarity and output enable survive a command reset.
        sysConfig1 = (sysConfig1 & 0x00f0) | 0x4000;
    }
    interrupt = irqMaster | (powerOn ? irqRead : irqReset);
}

bool OmapOneNand::irq() const {
    if (!(sysConfig1 & irqOutput)) return false;
    return bool(interrupt & irqMaster) == bool(sysConfig1 & irqHigh);
}

uint8_t* OmapOneNand::buffer(uint32_t offset, unsigned size) {
    if (within(offset, size, 0, bootMainBytes)) return mainWindow.data() + offset;
    if (within(offset, size, bootSpareBase, bootSpare.size())) return bootSpare.data() + (offset - bootSpareBase);
    for (unsigned bank = 0; bank < dataSpare.size(); ++bank) {
        const auto main = dataMainBase + bank * pageBytes;
        const auto spare = dataSpareBase + bank * spareBytes;
        if (within(offset, size, main, pageBytes)) return mainWindow.data() + offset;
        if (within(offset, size, spare, spareBytes)) return dataSpare[bank].data() + (offset - spare);
    }
    return nullptr;
}

uint16_t OmapOneNand::readWord(uint32_t word) const {
    switch (word) {
        case 0xf000: return manufacturer;
        case 0xf001: return device;
        case 0xf002: return 0;
        case 0xf003: return pageBytes;
        case 0xf004: return bootMainBytes / 2;
        case 0xf005: return 0x0201;
        case regStartBuffer: return startBuffer;
        case regCommand: return lastCommand;
        case regConfig1: return sysConfig1;
        case regConfig2: return sysConfig2;
        case regStatus: return status;
        case regInterrupt: return interrupt;
        case regStartBlock: return startBlock;
        case regProtection:
            switch (protection[block()]) {
                case Protection::unlocked: return 4;
                case Protection::locked: return 2;
                case Protection::tight: return 1;
            }
            return 0;
        default:
            if (word >= regStart && word < regStart + addresses.size()) return addresses[word - regStart];
            // Prepared pages have no injected ECC errors.
            return 0;
    }
}

void OmapOneNand::writeWord(uint32_t word, uint16_t value) {
    switch (word) {
        case regStartBuffer: startBuffer = value & 0x0f03; break;
        case regCommand: command(value); break;
        case regConfig1: sysConfig1 = value; break;
        case regConfig2: sysConfig2 = value; break;
        case regInterrupt:
            if (!(value & irqMaster)) interrupt = 0;
            break;
        case regStartBlock: startBlock = value & (blocks - 1); break;
        default:
            if (word >= regStart && word < regStart + addresses.size()) addresses[word - regStart] = value;
            break;
    }
}

bool OmapOneNand::readRegisters(uint32_t offset, unsigned size, void* value) const {
    if (offset < 0x1e000 || offset >= windowBytes || size > windowBytes - offset) return false;
    auto* bytes = static_cast<uint8_t*>(value);
    if (size == 1) {
        *bytes = static_cast<uint8_t>(readWord(offset / 2) >> (8 * (offset & 1)));
        return true;
    }
    if ((offset & 1) || (size != 2 && size != 4)) return false;
    for (unsigned i = 0; i < size; i += 2) {
        const auto word = readWord((offset + i) / 2);
        bytes[i] = static_cast<uint8_t>(word);
        bytes[i + 1] = static_cast<uint8_t>(word >> 8);
    }
    return true;
}

bool OmapOneNand::access(uint32_t offset, uint_fast8_t size, bool write, void* value) {
    if (size == 0 || offset >= windowBytes || size > windowBytes - offset) return false;
    auto* bytes = static_cast<uint8_t*>(value);
    const bool bootWord = size == 2 && !(offset & 1) &&
        (offset < bootMainBytes || within(offset, size, bootSpareBase, bootSpare.size()));
    if (write) {
        const bool finishBootLoad = bootLoadPending && bootWord && readHalfword(bytes) == 0;
        bootLoadPending = bootWord && readHalfword(bytes) == bootLoad;
        if (finishBootLoad) {
            loadBootPage();
            return true;
        }
        if (bootLoadPending) {
            readId = false;
            return true;
        }
        if (offset == 0 && size == 2) {
            const uint16_t word = readHalfword(bytes);
            if (word == readIdentification) {
                readId = true;
                return true;
            }
            if (word == nandReset) {
                command(hotReset);
                return true;
            }
        }
    }
    if (!write && readId && offset < 6 && size <= 6 - offset) {
        constexpr std::array<uint8_t, 6> id{uint8_t(manufacturer), 0, uint8_t(device), 0, 0, 0};
        std::memcpy(bytes, id.data() + offset, size);
        return true;
    }
    if (auto* ram = buffer(offset, size)) {
        if (write) std::memcpy(ram, value, size);
        else std::memcpy(value, ram, size);
        return true;
    }

    if (!write && readRegisters(offset, size, value)) return true;
    if (write && offset >= 0x1e000 && !(offset & 1) && (size == 2 || size == 4)) {
        for (unsigned i = 0; i < size; i += 2)
            writeWord((offset + i) / 2, readHalfword(bytes + i));
    } else if (!write) {
        std::memset(value, 0xff, size);
    }
    return true;
}

bool OmapOneNand::setProtection(Protection next) {
    auto& current = protection[startBlock];
    if (current == Protection::tight) return next == Protection::tight;
    if (next == Protection::tight && current != Protection::locked) return false;
    current = next;
    return true;
}

bool OmapOneNand::transferPage(bool writing, bool spareOnly) {
    const unsigned flashSector = addresses[7] & 3;
    const unsigned bufferSector = (startBuffer >> 8) & 3;
    const unsigned rawCount = startBuffer & 3;
    const unsigned count = rawCount ? rawCount : sectorsPerPage;
    const unsigned bank = (startBuffer >> 10) & 1;
    if (!(startBuffer & 0x800) || flashSector + count > sectorsPerPage || bufferSector + count > sectorsPerPage)
        return false;

    const unsigned pageInBlock = (addresses[7] >> 2) & (pagesPerBlock - 1);
    const unsigned page = block() * pagesPerBlock + pageInBlock;
    if (otpMode && block() != 0) return false;
    if (writing && (otpMode || protection[block()] != Protection::unlocked)) {
        status |= lockError;
        return false;
    }
    if (writing || (otpMode && otp.empty())) {
        transfer.fill(0xff);
    } else if (otpMode) {
        std::copy_n(otp.data() + size_t(pageInBlock) * rawPageBytes, rawPageBytes, transfer.data());
    } else if (!nandReadRawPage(nand, page, transfer.data())) {
        return false;
    }

    auto* main = mainWindow.data() + dataMainBase + bank * pageBytes + bufferSector * sectorBytes;
    auto* spare = dataSpare[bank].data() + bufferSector * sectorSpare;
    auto* flashMain = transfer.data() + flashSector * sectorBytes;
    auto* flashSpare = transfer.data() + pageBytes + flashSector * sectorSpare;
    if (writing) {
        if (!spareOnly) std::copy_n(main, count * sectorBytes, flashMain);
        std::copy_n(spare, count * sectorSpare, flashSpare);
        if (!spareOnly && !(sysConfig1 & 0x200))
            for (unsigned i = 0; i < count; ++i)
                mainEcc(flashMain + i * sectorBytes, flashSpare + i * sectorSpare + 8);
        if (watchCycle != UINT64_MAX)
            std::fprintf(stderr, "nandwr page=%u block=%u unit=%u spareOnly=%d cyc=%llu\n",
                         page, block(), page / pagesPerBlock, spareOnly ? 1 : 0,
                         (unsigned long long)watchCycle);
        return nandProgramRawPage(nand, page, transfer.data());
    }
    if (!spareOnly) std::copy_n(flashMain, count * sectorBytes, main);
    std::copy_n(flashSpare, count * sectorSpare, spare);
    return true;
}

void OmapOneNand::loadBootPage() {
    constexpr unsigned pageMask = (pagesPerBlock - 1) << 2;
    const unsigned pageInBlock = (addresses[7] & pageMask) >> 2;
    interrupt = irqMaster | irqRead;
    status = 0;
    if (otpMode || !nandReadRawPage(nand, block() * pagesPerBlock + pageInBlock, transfer.data())) {
        status = error;
        return;
    }

    std::copy_n(transfer.data(), pageBytes, mainWindow.data() + dataMainBase);
    std::copy_n(transfer.data() + pageBytes, spareBytes, dataSpare[0].data());
    addresses[7] = (addresses[7] & ~pageMask) | (((pageInBlock + 1) << 2) & pageMask);
}

void OmapOneNand::command(uint16_t value) {
    lastCommand = value;
    status = 0;
    interrupt = irqMaster;
    bool ok = true;
    switch (value) {
        case load:
        case loadSpare:
            interrupt |= irqRead;
            ok = transferPage(false, value == loadSpare);
            break;
        case program:
        case programSpare:
            interrupt |= irqWrite;
            ok = transferPage(true, value == programSpare);
            break;
        case 0x95: {
            interrupt |= irqErase;
            auto next = std::find(pendingErase.begin(), pendingErase.end(), blocks);
            if (otpMode || protection[block()] != Protection::unlocked) {
                status |= lockError;
                ok = false;
            } else if (next == pendingErase.end()) {
                ok = false;
            } else {
                *next = block();
                status |= 0x8000;
            }
            break;
        }
        case erase:
            interrupt |= irqErase;
            if (otpMode || protection[block()] != Protection::unlocked) {
                status |= lockError;
                ok = false;
            } else {
                for (auto queued : pendingErase) {
                    if (queued == blocks) break;
                    if (protection[queued] != Protection::unlocked) {
                        status |= lockError;
                        ok = false;
                    } else if (!nandEraseRawBlock(nand, queued * pagesPerBlock)) {
                        ok = false;
                    }
                }
                pendingErase.fill(blocks);
                if (!nandEraseRawBlock(nand, block() * pagesPerBlock)) ok = false;
            }
            if (watchCycle != UINT64_MAX)
                std::fprintf(stderr, "nanderase block=%u cyc=%llu\n", block(),
                             (unsigned long long)watchCycle);
            break;
        case 0x71:
            interrupt |= irqRead;
            ok = !otpMode;
            for (unsigned i = 0; ok && i < pagesPerBlock; ++i) {
                ok = nandReadRawPage(nand, block() * pagesPerBlock + i, transfer.data()) &&
                     std::all_of(transfer.begin(), transfer.end(), [](uint8_t x) { return x == 0xff; });
            }
            break;
        case lock: ok = setProtection(Protection::locked); break;
        case lockTight: ok = setProtection(Protection::tight); break;
        case unlock: ok = setProtection(Protection::unlocked); break;
        case unlockAll:
            for (auto& blockProtection : protection)
                if (blockProtection != Protection::tight) blockProtection = Protection::unlocked;
            break;
        case accessOtp: otpMode = block() == 0; ok = otpMode; break;
        case nandReset:
            pendingErase.fill(blocks);
            otpMode = false;
            interrupt |= irqReset;
            break;
        case hotReset: reset(false); break;
        default: ok = false; break;
    }
    if (!ok) status |= error;
}
