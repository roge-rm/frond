#include "hhe_prism_cf.h"

#include "machine_state_archive.h"

namespace {
constexpr uint32_t prismOptionAddress = 0x3e0;
constexpr uint32_t optionAddress = 0x1f0;
constexpr uint8_t cardInterrupt = 0x02;  // the card status register's interrupt bit, which Sony's driver tests

// SyChip Pegasus configuration, with a 3.3 V I/O window and level interrupts.
constexpr uint8_t cis[] = {
    0x01, 0x03, 0xdb, 0x01, 0xff,
    0x15, 0x21, 0x05, 0x00, 'S', 'y', 'C', 'h', 'i', 'p', 0,
    'P', 'e', 'g', 'a', 's', 'u', 's', ' ', 'W', 'L', 'A', 'N', ' ', 'C', 'F', ' ',
    'M', 'o', 'd', 'u', 'l', 'e', 0, 0xff,
    0x20, 0x04, 0x6f, 0x02, 0x0b, 0x03,
    0x21, 0x02, 0x06, 0x00,
    0x1a, 0x05, 0x01, 0x01, 0xf0, 0x01, 0x03,
    0x1b, 0x09, 0xc1, 0x41, 0x19, 1, 0xb5, 0xe7, 0x40, 0x47, 0x20,
    0x14, 0x00,
    0xff,
};

// Sony's drivers match the manufacturer, the names and the 64-byte I/O window.
constexpr uint8_t wl110Cis[] = {
    0x01, 0x03, 0x00, 0x00, 0xff,
    0x20, 0x04, 0x04, 0x00, 0x03, 0x20,
    0x21, 0x02, 0x06, 0x00,
    0x15, 0x32, 0x05, 0x00, 'S', 'o', 'n', 'y', ' ', 'C', 'o', 'r', 'p', 'o', 'r', 'a', 't', 'i', 'o', 'n', 0,
    'P', 'E', 'G', 'A', '-', 'W', 'L', '1', '1', '0', 0,
    'C', 'F', ' ', 'N', 'e', 't', 'w', 'o', 'r', 'k', ' ', 'A', 'd', 'a', 'p', 't', 'e', 'r', 0, 0xff,
    0x1a, 0x05, 0x01, 0x01, 0xe0, 0x03, 0x01,
    0x1b, 0x08, 0xc1, 0x41, 0x19, 1, 0xb5, 0x1e, 0x46, 0x20,
    0x14, 0x00,
    0xff,
};
static_assert(std::size(wl110Cis) == 3 + 2 + 6 + 4 + 2 + 0x32 + 7 + 10 + 2 + 1);

// The board record at 0x390000: an empty first entry, the MAC address as entry 0x101 and the end entry.
constexpr uint32_t boardRecordPage = 0x390000 >> 7;
constexpr auto mac = HhePrismCf::mac;
constexpr uint16_t boardRecord[] = {
    2, 0x0001, 0,
    4, 0x0101, uint16_t(mac[0] | mac[1] << 8), uint16_t(mac[2] | mac[3] << 8), uint16_t(mac[4] | mac[5] << 8),
    2, 0x0000, 0,
};

bool validWidth(uint32_t offset, unsigned width, unsigned limit) {
    return (width == 1 || width == 2 || width == 4) && offset < limit &&
           width <= limit - offset && !(offset & (width - 1));
}
}

void HhePrismCf::reset() {
    prism.Reset();
    auxEnabled = false;
    bootstrap = true;
    hcr = 0;
    auxPage = auxOffset = 0;
    params = {};
    aux.clear();
}

void HhePrismCf::setPowered(bool on) {
    if (powered == on) return;
    reset();
    powered = on;
}

bool HhePrismCf::attribute(uint32_t offset, unsigned width, bool writing, uint32_t& value) {
    if (!validWidth(offset, width, 0x800)) return false;
    if (!powered) {
        if (!writing) value = UINT32_MAX;
        return true;
    }
    if (writing) {
        if (offset == optionAddress || offset == prismOptionAddress) write(0x40, value);
        else if (offset == optionAddress + 1 || offset == optionAddress + 2 ||
                 offset == prismOptionAddress + 2) write(0x42, value);
        return true;
    }
    const uint8_t* tuples = board == Board::wl110 ? wl110Cis : cis;
    const size_t tupleBytes = board == Board::wl110 ? sizeof(wl110Cis) : sizeof(cis);
    value = 0;
    for (unsigned lane = 0; lane < width; ++lane) {
        const auto index = offset + lane;
        uint8_t byte = 0xff;
        if (index == optionAddress || index == prismOptionAddress) byte = read(0x40);
        else if (index == optionAddress + 1 || index == optionAddress + 2 ||
                 index == prismOptionAddress + 2) byte = hcr | (board == Board::wl110 && irq() ? cardInterrupt : 0);
        else if (!(index & 1) && index / 2 < tupleBytes) byte = tuples[index / 2];
        value |= uint32_t(byte) << (8 * lane);
    }
    return true;
}

bool HhePrismCf::access(uint32_t offset, unsigned width, bool writing, uint32_t& value) {
    if (!validWidth(offset, width, 0x80)) return false;
    if (!powered) {
        if (!writing) value = UINT32_MAX;
        return true;
    }
    if (width == 1) {
        const unsigned shift = (offset & 1) * 8;
        const unsigned reg = offset & ~1u;
        if (writing) write(reg, uint16_t(value & 0xff) << shift);
        else value = (read(reg) >> shift) & 0xff;
    } else if (writing) {
        write(offset, value);
        if (width == 4) write(offset + 2, value >> 16);
    } else {
        value = read(offset);
        if (width == 4) value |= uint32_t(read(offset + 2)) << 16;
    }
    return true;
}

uint16_t HhePrismCf::read(uint32_t offset) {
    switch (offset) {
        case 0x14: return auxEnabled ? 0xc000 : 0;
        case 0x3a: return auxPage;
        case 0x3c: return auxOffset;
        case 0x3e: return transferAux(false, 0);
        case 0x40: return prism.ReadAttribute(prismOptionAddress);
        case 0x42: return hcr;
        default: return offset < 0x40 ? prism.ReadIo(offset) : 0xffff;
    }
}

void HhePrismCf::write(uint32_t offset, uint16_t value) {
    switch (offset) {
        case 0x00:
            if (prism.IoConfigured() && !(value & 0x3f)) bootstrap = false;
            prism.WriteIo(offset, value);
            break;
        case 0x02: case 0x04: case 0x06:
            params[(offset - 2) / 2] = value;
            prism.WriteIo(offset, value);
            break;
        case 0x14:
            if (value == 0x8000 && params == std::array<uint16_t, 3>{0xfe01, 0xdc23, 0xba45}) auxEnabled = true;
            if (value == 0x4000 || value == 0) auxEnabled = false;
            break;
        case 0x3a: auxPage = value; break;
        case 0x3c: auxOffset = value & 0x037e; break;
        case 0x3e: transferAux(true, value); break;
        case 0x40:
            if (value & 0x80) auxEnabled = false;
            prism.WriteAttribute(prismOptionAddress, value);
            break;
        case 0x42: hcr = value; break;
        default:
            if (offset < 0x40) prism.WriteIo(offset, value);
            break;
    }
}

uint16_t HhePrismCf::transferAux(bool writing, uint16_t value) {
    // Before INIT the driver uses the startup AUX window for its boot vectors.
    if (!(bootstrap && prism.IoConfigured()) && !auxEnabled && !(hcr & 0x08)) return 0;
    const unsigned word = (auxOffset & 0x7e) / 2;
    const uint32_t key = (uint32_t(auxOffset >> 8) << 16) | auxPage;
    auto page = aux.find(key);
    if (writing) {
        if (page == aux.end() && aux.size() < auxPageLimit) page = aux.try_emplace(key).first;
        if (page != aux.end()) page->second[word] = value;
    } else {
        value = page != aux.end() ? page->second[word]
              : board == Board::palm && key == boardRecordPage && word < std::size(boardRecord) ? boardRecord[word] : 0;
    }
    auxOffset &= 0x0300;
    if (word + 1 == auxPageWords) ++auxPage;
    else auxOffset |= (word + 1) * 2;
    return value;
}


std::vector<uint8_t> HhePrismCf::save() {
    std::vector<uint8_t> bytes;
    StateWriter state(bytes);
    uint16_t version = 2;
    auto card = prism.Save();
    auto pages = uint16_t(aux.size());
    state.Fixed16(version).DoBool(powered).DoBool(auxEnabled).Do8(hcr)
        .Do16(auxPage).Do16(auxOffset).DoBuffer16(params.data(), params.size())
        .DoVector(card, Dcf660w::maxSnapshotBytes).Do16(pages);
    for (auto& [address, words] : aux) {
        auto key = address;
        state.Do32(key).DoBuffer16(words.data(), words.size());
    }
    state.DoBool(bootstrap);
    return bytes;
}

bool HhePrismCf::load(const uint8_t* bytes, size_t size) {
    if (!bytes || size > maxSnapshotBytes) return false;
    HhePrismCf candidate(board);
    StateReader state(bytes, size);
    uint16_t version = 0, pages = 0;
    std::vector<uint8_t> card;
    state.Do16(version).Require(version == 1 || version == 2, "Prism state version")
        .DoBool(candidate.powered).DoBool(candidate.auxEnabled).Do8(candidate.hcr)
        .Do16(candidate.auxPage).Do16(candidate.auxOffset).DoBuffer16(candidate.params.data(), candidate.params.size())
        .DoVector(card, Dcf660w::maxSnapshotBytes).Do16(pages);
    state.Require(pages <= auxPageLimit && !(candidate.auxOffset & ~0x037e), "Prism AUX state");
    for (unsigned i = 0; i < pages && state.ok(); ++i) {
        uint32_t key = 0;
        std::array<uint16_t, auxPageWords> words{};
        state.Do32(key).DoBuffer16(words.data(), words.size());
        state.Require(key < 0x40000 && candidate.aux.emplace(key, words).second, "Prism AUX page");
    }
    if (version >= 2) state.DoBool(candidate.bootstrap);
    if (!state.complete() || !candidate.prism.Load(card.data(), card.size())) return false;
    if (version == 1) candidate.bootstrap = !candidate.hcr && !candidate.prism.IoConfigured();
    candidate.prism.transmitFrame = std::move(prism.transmitFrame);
    *this = std::move(candidate);
    return true;
}
