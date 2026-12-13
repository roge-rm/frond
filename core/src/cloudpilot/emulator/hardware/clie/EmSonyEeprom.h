#ifndef _EM_SONY_EEPROM_H_
#define _EM_SONY_EEPROM_H_

#include <array>
#include <cstdint>

// The 64-word, 16-bit EEPROM on the Sony port K bus.
class EmSonyEeprom {
   public:
    EmSonyEeprom() { words.fill(0xffff); }

    void SetWord(unsigned address, uint16_t value) { words[address] = value; }

    void Deselect() {
        command = data = bits = address = 0;
        output = true;
    }

    void Reset() {
        Deselect();
        writable = false;
    }

    void Clock(bool input) {
        if (bits < commandBits) {
            if (!bits && !input) return;
            command = (command << 1) | input;
            if (++bits != commandBits) return;

            address = command & addressMask;
            const unsigned special = address >> 4;
            switch (Opcode()) {
                case 2: output = false; break;  // Dummy zero before the first read clock.
                case 3:
                    if (writable) words[address] = 0xffff;
                    break;
                case 0:
                    if (special == 0 || special == 3) writable = special == 3;
                    if (special == 2 && writable) words.fill(0xffff);
                    break;
                default: break;
            }
            return;
        }

        const unsigned dataBits = bits - commandBits;
        if (Opcode() == 2) {
            output = (words[address] >> (wordBits - 1 - dataBits)) & 1;
            if (++bits == commandBits + wordBits) {
                address = (address + 1) & addressMask;
                bits = commandBits;
            }
        } else if (dataBits < wordBits && (Opcode() == 1 || (Opcode() == 0 && address >> 4 == 1))) {
            data = (data << 1) | input;
            if (++bits == commandBits + wordBits && writable) {
                if (Opcode() == 1) words[address] = data;
                else words.fill(data);
            }
        }
    }

    void PortKChanged(uint8_t previous, uint8_t current) {
        if (!(current & select)) Deselect();
        else if (!(previous & clock) && (current & clock)) Clock(current & dataIn);
    }

    uint32_t ReadPortK(uint32_t port, uint8_t direction) const {
        // The guest releases PK2 after sending a read command. The EEPROM then drives PK2.
        if ((direction & dataIn) || !(port & select)) return port;
        const bool high = bits < commandBits || Opcode() != 2 || output;
        return high ? port | dataIn : port & ~dataIn;
    }

    template <typename Chunk>
    void Save(Chunk& chunk) const {
        chunk.Put32(1);
        chunk.Put16(command);
        chunk.Put16(data);
        chunk.Put8(bits);
        chunk.Put8(address);
        chunk.Put8(output);
        chunk.Put8(writable);
        for (auto word : words) chunk.Put16(word);
    }

    template <typename Chunk>
    bool Load(Chunk& chunk) {
        if (chunk.Get32() != 1) return false;

        command = chunk.Get16();
        data = chunk.Get16();
        bits = chunk.Get8();
        address = chunk.Get8();
        const unsigned savedOutput = chunk.Get8(), savedWritable = chunk.Get8();
        for (auto& word : words) word = chunk.Get16();
        if (!chunk.IsAtEnd() || command > 0x1ff || address > addressMask ||
            bits > commandBits + wordBits || (Opcode() == 2 && bits == commandBits + wordBits) ||
            savedOutput > 1 || savedWritable > 1)
            return false;

        output = savedOutput;
        writable = savedWritable;
        return true;
    }

   private:
    unsigned Opcode() const { return (command >> 6) & 3; }

    static constexpr uint32_t select = 0x01, clock = 0x02, dataIn = 0x04;
    static constexpr unsigned addressMask = 63, commandBits = 9, wordBits = 16;
    std::array<uint16_t, addressMask + 1> words{};
    uint16_t command{0}, data{0};
    uint8_t bits{0}, address{0};
    bool output{true}, writable{false};
};

#endif  // _EM_SONY_EEPROM_H_
