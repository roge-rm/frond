// The Tungsten E's touch panel, battery and audio codec, on uWire chip select 0.
// A command word has the direction in bit 15, the page in bits 11 to 14 and the register in bits 5 to 10.
struct Tsc2102 {
    static constexpr unsigned pages = 3, pageSize = 64;
    static constexpr unsigned adcControl = 0, adcStatus = 1, resetControl = 4;   // Page 1
    static constexpr unsigned dacVolume = 2, audioControl2 = 4, powerControl = 5, audioControl3 = 6;               // Page 2
    static constexpr uint16_t continuous = 0x8000, stopped = 0x4000;
    static constexpr uint16_t batteryReady = 0x0040, scanReady = 0x0780;

    std::array<uint16_t, pages * pageSize> registers{};
    uint16_t command = 0;
    bool addressed = false, batteryRead = false;
    // BAT1, 4.1 V at 7.5 V full scale. The host sets it, so it isn't saved.
    uint16_t battery = 2239;

    Tsc2102() { reset(); }

    void reset() {
        registers.fill(0);
        registers[pageSize + adcControl] = stopped;
        registers[2 * pageSize + dacVolume] = 0xffff;
        registers[2 * pageSize + powerControl] = 0xffc0;
        batteryRead = false;
    }

    void deselect() { addressed = false; }

    unsigned index() const { return ((command >> 11) & 15) * pageSize + ((command >> 5) & 63); }
    void next() { command = (command & ~0x07e0) | ((command + 0x20) & 0x07e0); }

    void send(uint16_t word) {
        if (!addressed) {
            command = word;
            addressed = true;
            return;
        }
        const unsigned at = index();
        next();
        if (at == pageSize + resetControl && word == 0xbb00) return reset();
        if (at >= registers.size()) return;
        registers[at] = word;
        // Conversions finish at once. Scan functions 6 and 7 read the battery inputs.
        if (at == pageSize + adcControl) {
            const unsigned function = (word >> 10) & 15;
            batteryRead = function == 6 || function == 11;
        }
    }

    uint16_t receive(bool penDown, uint16_t x, uint16_t y) {
        const unsigned at = index();
        next();
        if (at >= registers.size()) return 0;
        const uint16_t value = registers[at];
        switch (at) {
            case 0: return penDown ? x : 0;
            case 1: return penDown ? y : 0;
            case 2: return penDown ? 400 : 0;
            case 3: return penDown ? 600 : 0;
            case 5: return battery;
            case pageSize + adcControl:
                return (value & 0x3fff) | (penDown ? continuous : 0) | (batteryRead || !scanning(value) ? stopped : 0);
            case pageSize + adcStatus: {
                uint16_t ready = batteryRead ? batteryReady : 0;
                if (penDown && scanning(registers[pageSize + adcControl])) ready |= scanReady;
                return ready | (ready ? 0x0800 : 0);
            }
            case 2 * pageSize + audioControl2: return value | 0x000c;   // Volume ramps are done.
            // The revision in the low bits. The DAL turns the volume steps round for one under 3.
            case 2 * pageSize + audioControl3: return (value & ~7) | 3;
            case 2 * pageSize + powerControl: {
                // The status bits follow the ADC, DAC and output power bits.
                const uint16_t done = (value & 0x0400 ? 0x0040 : 0) | (value & 0x0200 ? 0x0080 : 0) |
                                      (value & 0x2000 ? 0x0800 : 0);
                return (value & ~0x08c0) | done;
            }
        }
        return value;
    }

    // Bit 15 powers the codec down, and its clocks to McBSP1 with it.
    bool codecOn() const { return !(registers[2 * pageSize + powerControl] & 0x8000); }

    // The DAC volume, 0.5 dB down a step, with a mute bit a side.
    float codecGain(bool right) const {
        const unsigned volume = registers[2 * pageSize + dacVolume] >> (right ? 0 : 8);
        return !codecOn() || (volume & 0x80) ? 0 : std::pow(10.0f, -float(volume & 0x7f) / 40);
    }

    static bool scanning(uint16_t control) { return (control & continuous) && !(control & stopped); }

    template <class Helper>
    void state(Helper& h) {
        for (auto& reg : registers) h.Do16(reg);
        h.Do16(command).DoBool(addressed).DoBool(batteryRead);
    }
};
