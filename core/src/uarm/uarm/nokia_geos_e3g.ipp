uint32_t Board::decodeE3gAddress(uint32_t address) const {
    const bool resetArea = address >= 0xffff0000;
    address &= PhysicalMask;
    if (resetArea || address >= 0x03ff0000) return address;
    if (address >= 0xb0000 && address < 0xc0000) {
        for (unsigned window = 0; window != 4; ++window) {
            const auto compare = e3gPorts[0xc10 + 2 * window];
            if ((compare & 0xbf) != (0x80 | (address >> 14))) continue;
            const auto index = 0xc18 + 2 * window;
            const uint32_t page = e3gPorts[index] | (e3gPorts[index + 1] & 0xf) << 8;
            return (page << 14) | (address & 0x3fff);
        }
    }
    if (address >= 0xbc000 && address < 0x100000) return OsFlash + 0x200000 + address;
    return address;
}

void Board::e3gPowerEvent(unsigned source) {
    const auto offset = source / 8;
    const auto bit = uint8_t(1 << (source % 8));
    e3gPorts[0xcac + offset] |= bit;
    if (e3gPorts[0xcaa + offset] & bit) e3gPorts[0xcae] &= ~0x80;
    if (e3gPorts[0xca8 + offset] & bit) lidNmi = true;
}

uint8_t Board::readE3gPort(uint16_t address) {
    switch (address) {
        case 0xf822: return 2;
        case 0xf823: return 0;
        case 0xf867: return e3gPorts[0x866] & ~0x0c;
        case 0xf86b: return e3gPorts[0x86a] & ~0x80;
        case 0xf873:
            return (e3gPorts[0x872] & 0x3f) | (phonePowered ? 0x40 : 0) | (lidOpened ? 0x80 : 0);
        case 0xf901: return crtc[crtcIndex];
        case 0xfcac: case 0xfcad: {
            const auto index = address - 0xf000;
            const auto status = e3gPorts[index];
            e3gPorts[index] = 0;
            return status;
        }
        case 0xfc34: case 0xfc35: {
            uint16_t rows = 0xffff;
            for (unsigned column = 0; column < keys.size(); ++column)
                if (!(e3gPorts[0xc30] & (1u << column)) && (e3gPorts[0xc32] & (1u << column)))
                    rows &= ~keys[column];
            return rows >> (8 * (address & 1));
        }
        default:
            return address - 0xf000u < e3gPorts.size() ? e3gPorts[address - 0xf000] : 0xff;
    }
}

void Board::writeE3gPort(uint16_t address, uint8_t value) {
    if (address - 0xf000u >= e3gPorts.size()) return;
    if (address == 0xf3f8) {
        writeExternal(address, value);
        return;
    }
    const auto previous = e3gPorts[address - 0xf000];
    e3gPorts[address - 0xf000] = value;
    switch (address) {
        case 0xf872:
            if ((value & 0x10) && !(previous & 0x10) && !phonePowered) {
                phonePowered = true;
                phone.start();
                phoneDeadline = timerCycles + cpuClock() / 4;
                e3gPowerEvent(1);
            }
            break;
        case 0xf900: crtcIndex = value; break;
        case 0xf901: crtc[crtcIndex] = value; break;
        default:
            if (address >= 0xfc10 && address <= 0xfc1f) invalidateReadPages();
            break;
    }
}

std::vector<uint8_t> Board::e3gInnerFrame() const {
    constexpr unsigned width = 640, height = 200;
    std::vector<uint8_t> result(width * height, 255);
    const auto mode = e3gPorts[0x906];
    const unsigned bpp = (mode & 3) == 2 ? 4 : 2;
    const uint32_t stride = e3gPorts[0x902] | (e3gPorts[0x903] << 8);
    const uint32_t segment = uint32_t(e3gPorts[0x904]) << 16;
    const uint32_t start = uint32_t(crtc[0xc]) << 8 | crtc[0xd];
    const uint32_t base = segment + start;
    if (!(mode & 0x40) || stride < width * bpp / 8 || base + height * stride > ram.size())
        return result;
    const auto mask = (1u << bpp) - 1;
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            const unsigned bit = x * bpp;
            // Four-level output swaps the bytes of each 16-bit display word.
            const unsigned byte = (bit / 8) ^ (bpp == 2 ? 1 : 0);
            unsigned code = (ram[base + y * stride + byte] >> (bit % 8)) & mask;
            if (!(mode & 0x20)) code ^= mask;
            result[y * width + x] = code * 255 / mask;
        }
    }
    return result;
}
