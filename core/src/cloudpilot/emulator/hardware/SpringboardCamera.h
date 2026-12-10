#ifndef SpringboardCamera_h
#define SpringboardCamera_h

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

class Chunk;

class SpringboardCamera {
   public:
    using Capture = std::function<void(unsigned, unsigned, uint64_t, std::vector<uint8_t>&)>;
    using Encode = std::function<std::vector<uint8_t>(unsigned, unsigned, std::vector<uint8_t>&)>;

    void SetSource(Capture capture, Encode encode);
    void Reset();
    uint16_t Read(unsigned offset);
    void Write(unsigned offset, uint16_t value);
    bool Load(Chunk& chunk);

    template <typename T>
    void Save(T& chunk) {
        chunk.Put16(control);
        chunk.Put32(address);
        chunk.Put16(bus);
        chunk.Put8(serialPage);
        chunk.Put8(serialRegister);
        chunk.Put8(serialDevice);
        chunk.Put8(serialByte);
        chunk.Put8(serialBit);
        chunk.Put8(serialWord);
        chunk.PutBool(serialActive);
        chunk.PutBool(serialOutput);
        chunk.Put64(frameNumber);
        chunk.Put32(pixels.size());
        chunk.PutBuffer(registers.data(), registers.size());
        chunk.PutBuffer(pixels.data(), pixels.size());
    }

   private:
    void Clock(uint16_t value);
    uint16_t ReadPixels();
    void BuildPixels();

    static constexpr unsigned PreviewWidth = 160, PreviewHeight = 120;
    static constexpr unsigned RowStride = 3840;
    static constexpr unsigned MaxPixels = 2 * 1024 * 1024;

    Capture capture;
    Encode encode;
    std::array<uint8_t, 16 * 256> registers{};
    std::vector<uint8_t> pixels, rgb;
    uint16_t control{}, bus{};
    uint32_t address{};
    uint8_t serialPage{}, serialRegister{}, serialDevice{}, serialByte{}, serialBit{}, serialWord{};
    bool serialActive{}, serialOutput{};
    uint64_t frameNumber{};
};

#endif
