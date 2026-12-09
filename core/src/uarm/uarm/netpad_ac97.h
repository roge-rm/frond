#ifndef FROND_NETPAD_AC97_H
#define FROND_NETPAD_AC97_H

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>

struct WM9712L;
class StateReader;
class StateWriter;

class NetPadAc97 {
   public:
    using Microphone = std::function<int16_t()>;
    using Speaker = std::function<void(uint64_t, int16_t)>;
    NetPadAc97();
    void reset();
    bool access(unsigned offset, unsigned width, bool write, uint32_t& value, uint64_t ns);
    uint64_t nextEvent() const;
    unsigned advance(uint64_t ns, const Microphone& microphone, const Speaker& speaker);
    bool powered() const { return (control & 3) == 3; }
    unsigned recordingRate() const { return inputAt == UINT64_MAX ? 0 : variableRate ? inputHz : 48000; }
    void state(StateReader& archive);
    void state(StateWriter& archive);

   private:
    void updateCapture(uint64_t ns);
    template <class A> void visit(A& archive);
    static constexpr unsigned depth = 16;
    uint64_t commandAt = UINT64_MAX, inputAt = UINT64_MAX, outputAt = UINT64_MAX;
    uint16_t control = 0, command = 0, data = 0;
    unsigned inputHz = 0, outputHz = 48000;
    bool variableRate = false;
    std::deque<uint16_t> input, output;
    std::unique_ptr<WM9712L, void (*)(WM9712L*)> codec;
};

#endif
