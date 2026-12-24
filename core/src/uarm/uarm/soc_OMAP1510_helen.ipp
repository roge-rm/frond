// Parts on Nokia's Series 80 board (9300, 9300i, 9500) behind the I2C and uWire ports.
constexpr unsigned helenKeyboardReset = 14;  // GPIO, low
constexpr unsigned helenPhoneRequest = 8;    // GPIO, high to ask for the phone
constexpr uint32_t helenDiskBytes = 0x04000000;  // Chip select 0.
constexpr unsigned helenKeyboardPin = 2;     // MPUIO, high while a byte waits
constexpr unsigned helenPhoneWake = 3;       // MPUIO, high when the phone wants to send and RTS is off

// The inner keyboard's microcontroller. Each read gives one byte: a key number in bits 7-1 with bit 0
// set on release, or a lid code.
struct HelenKeyboard {
    static constexpr unsigned address = 0x56;
    static constexpr uint8_t lidOpen = 0xe0, lidClosed = 0xe1;
    std::array<uint8_t, 16> bytes{};
    uint8_t head = 0, count = 0;
    bool inReset = false, open = true;

    bool ready() const { return count != 0; }

    void push(uint8_t byte) {
        if (inReset || count == bytes.size()) return;
        bytes[(head + count++) % bytes.size()] = byte;
    }

    uint8_t read() {
        if (!count) return 0xff;
        const uint8_t byte = bytes[head];
        head = (head + 1) % bytes.size();
        --count;
        return byte;
    }

    void setLid(bool nowOpen) {
        if (nowOpen == open) return;
        open = nowOpen;
        push(open ? lidOpen : lidClosed);
    }

    // It reports the lid when it starts.
    void setReset(bool on) {
        if (on == inReset) return;
        inReset = on;
        head = count = 0;
        if (!on) push(open ? lidOpen : lidClosed);
    }

    template <typename Helper> void state(Helper& h) {
        h.DoBuffer(bytes.data(), bytes.size());
        h.Do8(head).Do8(count).DoBool(inReset).DoBool(open);
    }
    bool valid() const { return head < bytes.size() && count <= bytes.size(); }
};

// A panel on uWire: 9-bit words, a command with the top bit clear or a parameter with it set.
struct HelenPanel {
    uint8_t command = 0, gamma = 1, parameters = 0;
    bool awake = false, on = false;
    uint64_t reply = 0;
    unsigned replyBits = 0;

    void send(unsigned word) {
        const uint8_t byte = word;
        if (word & 0x100) {
            if (command == 0x26 && !parameters) gamma = byte;
            if (parameters < 255) ++parameters;
            return;
        }
        command = byte;
        parameters = 0;
        replyBits = 0;
        switch (byte) {
            case 0x01:
                awake = on = false;
                gamma = 1;
                break;
            // Replies follow one dummy bit.
            case 0x04:
                reply = 0;
                replyBits = 25;
                break;
            case 0x09:
                reply = status();
                replyBits = 33;
                break;
            case 0x10: awake = false; break;
            case 0x11: awake = true; break;
            case 0x28: on = false; break;
            case 0x29: on = true; break;
        }
    }

    uint32_t status() const {
        unsigned curve = 0;
        while (curve < 3 && gamma != (1u << curve)) ++curve;
        return (awake ? 1u << 31 | 1u << 17 : 0) | (on ? 1u << 10 : 0) | curve << 6;
    }

    template <typename Helper> void state(Helper& h) {
        h.Do8(command).Do8(gamma).Do8(parameters).DoBool(awake).DoBool(on).Do64(reply).Do32(replyBits);
    }

    uint16_t receive(unsigned bits) {
        uint16_t value = 0;
        while (bits--) value = value << 1 | (replyBits ? reply >> --replyBits & 1 : 0);
        return value;
    }
};

// One panel per uWire chip select.
struct HelenPanels {
    static constexpr unsigned coverSelect = 0;
    std::array<HelenPanel, 4> panels{};
    HelenCover cover;

    // Words go out from the top of the transmit register.
    uint16_t transfer(unsigned select, uint16_t data, unsigned txBits, unsigned rxBits) {
        auto& panel = panels[select];
        if (txBits == 9) {
            panel.send(data >> 7);
            if (select == coverSelect) cover.send(data >> 7);
        }
        return rxBits && rxBits <= 16 ? panel.receive(rxBits) : 0;
    }
};

// The OMAP1510's MMC controller with an empty slot: a command without a response ends, one that wants
// a response times out. The driver finds out this way that there is no card.
struct HelenMmc {
    static constexpr unsigned status = 0x10 / 4, interrupts = 0x14 / 4;
    std::array<uint16_t, 24> registers{};
    uint64_t finish = UINT64_MAX;

    bool irq() const { return registers[status] & registers[interrupts]; }

    bool access(unsigned offset, unsigned size, bool write, uint32_t& value, uint64_t now, uint32_t cpuHz) {
        const unsigned index = offset / 4;
        if (size != 2 || (offset & 3) || index >= registers.size()) return false;
        if (!write) {
            value = registers[index];
            return true;
        }
        if (index == status) registers[status] &= ~value;
        else registers[index] = value;
        // Commands need the block's power bit.
        if (!index && (registers[3] & 0x800)) {
            const unsigned divider = std::max(registers[3] & 0xff, 1);
            unsigned clocks = 48;
            if (value & 0x80) clocks += 80;         // The start-up clocks.
            if (value & 0x700) clocks += registers[6] & 0xff;  // The response time-out.
            finish = now + uint64_t(clocks) * divider * cpuHz / 48000000;
        }
        return true;
    }

    template <typename Helper> void state(Helper& h) {
        for (auto& reg : registers) h.Do16(reg);
        h.Do64(finish);
    }

    void tick() {
        finish = UINT64_MAX;
        registers[status] |= registers[0] & 0x700 ? 0x80 : 1;
    }
};
