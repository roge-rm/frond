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
        for (unsigned reg : {0x02, 0x04, 0x06}) codec[reg / 2] = 0x8000;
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

    void finishSent(float gain, AudioQueue* queue) {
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
            const auto level = [gain](unsigned bits) { return uint32_t(uint16_t(int(int16_t(bits) * gain))); };
            const uint32_t left = level(uint16_t((sent[3] & 0xff) << 8 | sent[4] >> 8));
            const uint32_t right = level(uint16_t((sent[4] & 15) << 12 | sent[5] >> 4));
            audioQueuePush(queue, left | right << 16);
        }
    }

    bool streamsTouch() const { return (codec[digitiser1 / 2] & 8) && codec[digitiser2 / 2] >> 14; }

    void buildReceived(bool penDown, uint16_t x, uint16_t y) {
        received.fill(0);
        uint16_t tag = 0x8000;
        if (answered) {
            tag |= 0x6000;
            received[2] = answerRegister << 8;
            received[4] = answer;
            answered = false;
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

    // The loudest output that isn't muted, with the PCM volume. Steps are 1.5 dB.
    float gain() const {
        const uint16_t pcm = codec[0x18 / 2];
        if ((pcm & 0x8000) || (codec[0x26 / 2] & 0x0200)) return 0;
        int output = -1;
        for (unsigned reg : {0x02, 0x04, 0x06}) {
            const uint16_t value = codec[reg / 2];
            if (value & 0x8000) continue;
            const int cut = value & 0x1f;
            output = output < 0 ? cut : std::min(output, cut);
        }
        if (output < 0) return 0;
        return std::min(1.0f, std::pow(10.0f, float(8 - (pcm & 0x1f) - output) * 1.5f / 20));
    }

    // Nothing answers on the 1-Wire line, so the DAL runs without its battery gauge.
    bool accessOneWire(unsigned offset, bool write, uint32_t& value) {
        if (offset & 3) return false;
        auto& reg = oneWire[offset / 4];
        if (offset == 4 || offset == 0xc) {
            if (!write) value = offset == 4 ? 0xff : 0;
            return true;
        }
        readWrite(reg, write, value);
        // Transfers finish at once.
        if (offset == 8) reg &= ~0x18;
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

    bool valid() const { return sentAt < sendWords && receivedAt < receiveWords && touchStep < 3; }

    template <class Helper>
    void state(Helper& h) {
        for (auto& reg : codec) h.Do16(reg);
        h.Do16(latch).Do8(answerRegister).Do16(answer).DoBool(answered);
        for (auto& reg : oneWire) h.Do8(reg);
        for (auto& reg : setup) h.Do32(reg);
        for (auto& word : sent) h.Do16(word);
        for (auto& word : received) h.Do16(word);
        h.Do8(sentAt).Do8(receivedAt).Do8(touchStep).Do8(touchWait).Do64(keys);
    }
};
