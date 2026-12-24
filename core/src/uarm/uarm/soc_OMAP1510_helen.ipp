// Parts on Nokia's Series 80 board (9300, 9300i, 9500) behind the I2C and uWire ports.
constexpr unsigned helenKeyboardReset = 14;  // GPIO, low
constexpr unsigned helenPhoneRequest = 8;    // GPIO, high to ask for the phone
constexpr unsigned helenCardDetect = 4;      // GPIO, low with a card in
constexpr unsigned helenBatteryCover = 7;    // MPUIO, high with the battery cover open
constexpr unsigned helenCardPower = 15;      // GPIO, high to power the slot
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
