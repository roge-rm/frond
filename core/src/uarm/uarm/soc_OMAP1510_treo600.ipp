// The Treo 600's AC'97 codec, output latch, 1-Wire block and 6x8 keypad.
struct Treo600 {
    static constexpr unsigned linkRate = 48000, burst = 96;             // AC'97 frames
    static constexpr unsigned sendWords = 6, receiveWords = 12;         // halfwords in a frame
    static constexpr unsigned touchFrames = 16;                         // between slot 5 samples
    // ULPD, EMIFS and USB DMA settings.
    static constexpr std::array<uint32_t, 6> setupAddresses{
        0xfffe0838, 0xfffe0848, 0xfffe084c, 0xfffecc3c, 0xfffb4040, 0xfffb4044};
    static constexpr unsigned digitiser1 = 0x76, digitiser2 = 0x78;

    std::array<uint16_t, 64> codec{};
    uint16_t latch = 0;
    std::array<uint8_t, 4> oneWire{};
    // The battery's gauge, read as a DS2760.
    Ds2761 gauge{1750};
    // The boot code sets these up and nothing here depends on them.
    std::array<uint32_t, setupAddresses.size()> setup{};
    // A register read waits here for the next frame back.
    uint8_t answerRegister = 0;
    uint16_t answer = 0;
    bool answered = false;
    // The frame being moved, which can be split over two DMA blocks.
    std::array<uint16_t, sendWords> sent{};
    std::array<uint16_t, receiveWords> received{};
    uint8_t sentAt = 0, receivedAt = 0;
    uint8_t touchStep = 0, touchWait = 0;
    // Keypad rows past the first two columns are saved here.
    uint64_t keys = 0;

    Treo600() { reset(); }

    void reset() {
        codec.fill(0);
        for (unsigned reg : {0x02, 0x04, 0x06, 0x1c}) codec[reg / 2] = 0x8000;
        codec[0x18 / 2] = 0x8808;
        codec[0x2a / 2] = 0;
        codec[0x28 / 2] = 0x0001;
        codec[0x2c / 2] = codec[0x32 / 2] = 0xbb80;
        codec[0x7c / 2] = 0x574d;   // Wolfson WM9705
        codec[0x7e / 2] = 0x4c05;
    }

    void command(unsigned reg, uint16_t value) {
        if (!reg) return reset();
        if (reg < 0x7c) codec[reg / 2] = value;
    }

    uint16_t read(unsigned reg) const {
        // Every section reports ready once it's powered.
        if (reg == 0x26) return (codec[reg / 2] & 0xff00) | (~(codec[reg / 2] >> 8) & 0x0f);
        return codec[reg / 2];
    }

    void finishSent(AudioQueue* queue) {
        const uint16_t tag = sent[0];
        if ((tag & 0xc000) == 0xc000) {
            const unsigned reg = (sent[1] >> 8) & 0x7e;
            if (sent[1] & 0x8000) {
                answerRegister = reg;
                answer = read(reg);
                answered = true;
            } else if (tag & 0x2000) command(reg, uint16_t(sent[2] << 4 | sent[3] >> 12));
        }
        if (queue && (tag & 0x9800) == 0x9800) {
            const float left = int16_t(uint16_t((sent[3] & 0xff) << 8 | sent[4] >> 8)) * volume(0x18, 8, 8);
            const float right = int16_t(uint16_t((sent[4] & 15) << 12 | sent[5] >> 4)) * volume(0x18, 0, 8);
            // The speaker hangs on the left line out, the earpiece on the right, and either is heard on both sides.
            const float mono = left * volume(0x02, 8, 0) + right * volume(0x02, 0, 0);
            const auto level = [](float value) { return uint32_t(uint16_t(int16_t(std::clamp(value, -32768.0f, 32767.0f)))); };
            audioQueuePush(queue, level(mono + left * volume(0x04, 8, 0)) | level(mono + right * volume(0x04, 0, 0)) << 16);
        }
    }

    bool streamsTouch() const { return (codec[digitiser1 / 2] & 8) && codec[digitiser2 / 2] >> 14; }

    // The recorder's converter is powered and its gain isn't muted.
    bool adcOn() const { return !(codec[0x26 / 2] & 0x0100) && !(codec[0x1c / 2] & 0x8000); }

    template <class Microphone>
    void buildReceived(bool penDown, uint16_t x, uint16_t y, const Microphone& microphone) {
        received.fill(0);
        uint16_t tag = 0x8000;
        if (answered) {
            tag |= 0x6000;
            received[2] = answerRegister << 8;
            received[4] = answer;
            answered = false;
        }
        if (adcOn()) {
            tag |= 0x1800;
            received[6] = received[8] = uint16_t(microphone());
        }
        if (streamsTouch() && ++touchWait >= touchFrames) {
            touchWait = 0;
            tag |= 0x0400;
            const uint16_t pen = penDown ? 0x8000 : 0;
            // The headset button's input is pulled up.
            received[10] = pen | (touchStep == 0 ? 0x1000 | (penDown ? x : 0) :
                                  touchStep == 1 ? 0x2000 | (penDown ? y : 0) : 0x4fff);
            touchStep = (touchStep + 1) % 3;
        }
        received[1] = tag;
    }

    // One side of a volume register, in 1.5 dB steps down from the step that is 0 dB. The lowest step is off.
    float volume(unsigned reg, unsigned shift, int unity) const {
        const uint16_t value = codec[reg / 2];
        const int step = (value >> shift) & 0x1f;
        if ((value & 0x8000) || (codec[0x26 / 2] & 0x0200) || step == 0x1f) return 0;
        return std::pow(10.0f, float(unity - step) * 1.5f / 20);
    }

    // The gauge measures over 33 milliohms. The DAL takes 1750 mAh as full and 162 mAh as empty, and lowers the charge
    // when the voltage is too low for it, so the curve stays above its limits.
    void setBattery(const BatteryPower& power) {
        static constexpr uint16_t centivolts[11]{353, 360, 366, 370, 374, 378, 382, 387, 393, 402, 410};
        const auto write = [this](unsigned address, int value) {
            gauge.memory[address] = uint8_t(value >> 8);
            gauge.memory[address + 1] = uint8_t(value);
        };
        const int milliampHours100 = 16200 + 1588 * power.Percent();
        const int milliamps = power.ChargeInProgress() ? 300 : power.ExternalPower() ? 0 : -100;
        write(0x0c, (BatteryPower::CurveCentivolts(centivolts, power.Percent()) * 10000 + 2440) / 4880 * 32);
        write(0x0e, milliamps * 33000 / 15625 * 8);
        write(0x10, (milliampHours100 * 330 + 6249) / 6250);
    }

    // The 1-Wire block: byte to send, byte received, control and interrupt status. Transfers finish at once.
    bool accessOneWire(unsigned offset, bool write, uint32_t& value) {
        constexpr unsigned initialise = 0x04, present = 0x08, go = 0x10, readBit = 0x02;
        if (offset & 3) return false;
        if (offset == 4 || offset == 0xc) {
            if (!write) value = oneWire[offset / 4];
            return true;
        }
        auto& reg = oneWire[offset / 4];
        readWrite(reg, write, value);
        if (offset != 8 || !write || !(reg & go)) return true;
        if (reg & initialise) {
            gauge.BusReset();
            reg |= present;
        } else if (reg & readBit) oneWire[1] = gauge.Transfer(0xff);
        // The DAL looks for a clip-on battery with 0x39 and for its own with 0x33.
        else if (gauge.phase == Ds2761::Phase::romCommand && oneWire[0] == 0x39) gauge.phase = Ds2761::Phase::idle;
        else gauge.Transfer(oneWire[0]);
        reg &= ~go;
        return true;
    }

    bool accessSetup(uint32_t address, bool write, uint32_t& value) {
        for (unsigned i = 0; i < setup.size(); ++i) {
            if (address != setupAddresses[i]) continue;
            readWrite(setup[i], write, value);
            return true;
        }
        return false;
    }

    bool valid() const { return sentAt < sendWords && receivedAt < receiveWords && touchStep < 3 && gauge.StateValid(); }

    template <class Helper>
    void state(Helper& h) {
        for (auto& reg : codec) h.Do16(reg);
        h.Do16(latch).Do8(answerRegister).Do16(answer).DoBool(answered);
        for (auto& reg : oneWire) h.Do8(reg);
        for (auto& reg : setup) h.Do32(reg);
        for (auto& word : sent) h.Do16(word);
        for (auto& word : received) h.Do16(word);
        h.Do8(sentAt).Do8(receivedAt).Do8(touchStep).Do8(touchWait).Do64(keys);
        h.DoBuffer(gauge.memory.data(), gauge.memory.size()).Do32(gauge.index);
        uint8_t phase = uint8_t(gauge.phase);
        h.Do8(phase);
        gauge.phase = Ds2761::Phase(phase);
    }
};
